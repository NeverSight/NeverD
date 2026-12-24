//===- ChatCompaction.cpp - Checkpoint planning and acceptance -----------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// Preserve ordered source turns on both projection and summary fallback.
//===----------------------------------------------------------------------===//
#include "HarnessLoop.h"

#include <QJsonDocument>
#include <QMap>
#include <QRegularExpression>
#include <QTextBoundaryFinder>
#include <QTimer>
#include <algorithm>

namespace neverd::harness {
namespace {
// Estimate only complete prose sentences. Do not infer the language from
// the current question or extrapolate a word rate to code, IDs or raw data.
qint64 proseBytes(const QString &text) {
  QTextBoundaryFinder sentences(QTextBoundaryFinder::Sentence, text);
  qint64 bytes = 0;
  for (qsizetype start = 0, end = sentences.toNextBoundary(); end > start;
       start = end, end = sentences.toNextBoundary()) {
    const auto span = QStringView{text}.sliced(start, end - start).trimmed();
    if (span.isEmpty() || span.back().category() != QChar::Punctuation_Other)
      continue;
    bool letters = false;
    qint64 size = 0;
    for (const auto c : span) {
      if (c.isLetter())
        letters = true;
      else if (c != u' ' && c.category() != QChar::Punctuation_Other) {
        size = 0;
        break;
      }
      size += c.unicode() < 128 ? 1 : c.unicode() < 2048 ? 2 : 3;
    }
    if (letters)
      bytes += size;
  }
  return bytes;
}

// The checkpoint model selects short verbatim facts, not offsets or
// replacement text. Resolve them only against unique public source spans.
// For older/stale checkpoints fall back to uncommon sentences in repetitive
// pastes. Neither path depends on the language of the UI or a cue dictionary.
QList<QStringView> excerptSentences(QStringView text, qsizetype head,
                                    qsizetype tail, const QJsonArray &facts,
                                    int &verified) {
  constexpr auto limit = model_limits::kChatRevisionExcerpts;
  constexpr auto span = model_limits::kChatExcerptCharacters;
  static const QRegularExpression parts(
      QStringLiteral(R"((?m)^\h*(\x60{3,}|~{3,})[^\r\n]*|^\h*>[^\r\n]*)"
                     R"(|([^\r\n.?!;。！？；؟؛]+[.?!;。！？；؟؛]*))"));
  QHash<QStringView, qsizetype> unique;
  QList<QStringView> selected;
  for (qsizetype i = 0; i < std::min<qsizetype>(limit, facts.size()); ++i) {
    const auto quote = facts.at(i).toString().trimmed();
    if (quote.isEmpty() || quote.size() > span || quote.contains(u'\n') ||
        quote.contains(u'\r'))
      continue;
    const auto offset = text.indexOf(quote);
    if (offset >= head && offset < tail && offset == text.lastIndexOf(quote))
      selected.append(text.sliced(offset, quote.size()));
  }

  QList<QStringView> kept;
  qsizetype remaining = span;
  const auto retain = [&](QStringView sentence) {
    // Include an original separator when possible, but never widen a
    // selection into a neighbouring example, quotation, or fenced block.
    const auto end = sentence.end() - text.begin();
    if (end < tail && sentence.size() < remaining && text[end] == u' ')
      sentence =
          text.sliced(sentence.begin() - text.begin(), sentence.size() + 1);
    if (sentence.size() > remaining || kept.size() == limit ||
        std::ranges::any_of(kept, [&](auto other) {
          return other.begin() < sentence.end() &&
                 sentence.begin() < other.end();
        }))
      return;
    kept.append(sentence);
    remaining -= sentence.size();
  };
  QChar fence;
  qsizetype fenceWidth = 0;
  for (auto it = parts.globalMatchView(text); it.hasNext();) {
    const auto match = it.next();
    if (match.hasCaptured(1)) {
      const auto marker = match.capturedView(1);
      if (fence.isNull()) {
        fence = marker.front();
        fenceWidth = marker.size();
      } else if (marker.front() == fence && marker.size() >= fenceWidth) {
        fence = {};
      }
      continue;
    }
    if (!fence.isNull() || !match.hasCaptured(2))
      continue;
    const auto sentence = match.capturedView(2).trimmed();
    if (sentence.isEmpty())
      continue;
    const auto start = sentence.begin() - text.begin();
    // A substring must not strip a negation from its sentence. Treat
    // punctuation inside a model-selected version or decimal as source.
    for (auto quote : selected)
      if (quote.begin() >= sentence.begin() && quote.begin() < sentence.end())
        retain(text.sliced(start, std::max(sentence.end(), quote.end()) -
                                      sentence.begin()));
    // Bound the fallback index independently of paste length. Model
    // selections are checked even after this index fills.
    if (sentence.size() > span / limit)
      continue;
    auto found = unique.find(sentence);
    if (found != unique.end())
      found.value() = -1;
    else if (unique.size() < span)
      unique.insert(sentence, start);
  }
  verified = kept.size();
  QList<QStringView> other;
  for (auto it = unique.cbegin(); it != unique.cend(); ++it) {
    const auto offset = it.value();
    if (offset >= 0 && offset < tail && offset + it.key().size() > head)
      other.append(it.key());
  }
  const auto earlier = [](auto a, auto b) { return a.begin() < b.begin(); };
  std::sort(other.begin(), other.end(), earlier);
  for (auto it = other.crbegin(); it != other.crend() && kept.size() < limit;
       ++it)
    retain(*it);
  std::sort(kept.begin(), kept.end(), earlier);
  return kept;
}

// Preserve the edges of a paste and complete source sentences in source
// order. Mark gaps without splitting a surrogate pair or duplicating text.
QString sourceExcerpt(QStringView text, const QJsonArray &facts, int &verified,
                      qsizetype *omittedReply = nullptr) {
  constexpr qsizetype span = model_limits::kChatExcerptCharacters;
  if (text.size() <= 3 * span)
    return {};
  qsizetype head = span, tail = text.size() - span;
  if (text[head].isLowSurrogate())
    --head;
  if (text[tail].isLowSurrogate())
    ++tail;
  QString result = text.first(head).toString();
  const auto gap = QStringLiteral("\n[… omitted …]\n");
  qsizetype omitted = 0;
  const auto skip = [&](qsizetype length) {
    if (omittedReply && !omitted)
      result += QStringLiteral("\n[… earlier reply excerpt; middle omitted, "
                               "ask for the original if needed …]\n");
    else
      result += gap;
    omitted += length;
  };
  auto cursor = head;
  for (auto part : excerptSentences(text, head, tail, facts, verified)) {
    const auto start = std::max<qsizetype>(cursor, part.begin() - text.begin());
    const auto end = std::min<qsizetype>(tail, part.end() - text.begin());
    if (start >= end)
      continue;
    if (start != cursor)
      skip(start - cursor);
    result += text.sliced(start, end - start);
    cursor = end;
  }
  if (cursor != tail)
    skip(tail - cursor);
  if (omittedReply)
    *omittedReply = omitted;
  return result + text.sliced(tail);
}

// Count distinct literal facts, not semantic equivalence. Never persist
// individual fact text or per-fact fingerprints in the transfer receipt.
QJsonObject factTransfer(const QString &previous, const QString &candidate) {
  const auto facts = [](const QString &text) {
    QSet<QString> values;
    const auto list =
        QJsonDocument::fromJson(text.toUtf8()).object()["facts"].toArray();
    for (const auto &v : list)
      values.insert(v.toString());
    return values;
  };
  const auto before = facts(previous);
  const auto after = facts(candidate);
  qsizetype carried = 0;
  for (const auto &value : before)
    carried += after.contains(value);
  return {{"in", before.size()},
          {"out", after.size()},
          {"carried", carried},
          {"dropped", before.size() - carried},
          {"added", after.size() - carried}};
}

// A one-eighth share below the normal summary allowance can starve even
// a short handoff. Keep any additional reservation within the user's cap.
int checkpointHeadroom(const ModelProfile &profile) {
  return std::min(profile.OutputTokens, model_limits::kCompactOutputTokens);
}
} // namespace

// Verify the public projection against the current revision. Never take a
// native action or a reasoning block for the answer to a plain request.
bool HarnessLoop::publicAnswer(const QJsonObject &reply, const QString &answer,
                               bool deepSeekChat) {
  auto content = reply["content"];
  if (content.isArray() && content.toArray().size() == 1) {
    const auto block = content.toArray().first().toObject();
    if (block["type"] == "output_text" || block["type"] == "text")
      content = block["text"];
  }
  return reply["role"] == "assistant" && content == answer &&
         !reply.contains("tool_calls") && !reply.contains("function_call") &&
         (!reply.contains("reasoning_content") || deepSeekChat);
}

bool HarnessLoop::publicPair(const QJsonObject &group, const QString &answer,
                             bool deepSeekChat) {
  const auto items = group["items"].toArray();
  return items.size() == 2 &&
         items.first() ==
             ProviderCodec::message("user", group["prompt"].toString()) &&
         publicAnswer(items.last().toObject(), answer, deepSeekChat);
}

// A complete old request next to a newer excerpt can look like the only
// actionable instruction. Present the public prefix as one ordered record
// instead, without changing the stored turns or any native exchange.
qsizetype HarnessLoop::appendRequestTimeline(QJsonArray &messages,
                                             const QJsonArray &groups,
                                             qsizetype first,
                                             qsizetype pairedFrom) {
  auto end = first;
  bool hasExcerpt = false;
  while (end < groups.size()) {
    const auto group = groups.at(end).toObject();
    if (!group["plainChat"].toBool())
      break;
    if (!group["requestOnly"].toBool() &&
        (!group["historicalPair"].toBool() || group["edited"].toBool() ||
         !publicPair(group, group["answer"].toString(), false)))
      break;
    hasExcerpt |= group["excerpt"].toBool();
    ++end;
  }
  if (!hasExcerpt)
    return first;

  // A restored short answer must not split the ordered requests at an
  // excerpt. Keep the role boundary: answers are a separate assistant
  // message, joined to the immutable request order, never user instructions.
  QJsonArray records, replies;
  for (auto i = first; i < end; ++i) {
    const auto group = groups.at(i).toObject();
    QJsonObject record{{"order", i - first + 1}, {"text", group["prompt"]}};
    if (group["excerpt"].toBool())
      record["partial"] = true;
    if (group["edited"].toBool())
      record["edited"] = true;
    records.append(record);
    if (i >= pairedFrom && !group["requestOnly"].toBool())
      replies.append(
          QJsonObject{{"order", i - first + 1}, {"text", group["answer"]}});
  }
  messages.append(ProviderCodec::message(
      "user",
      "Historical user turns, oldest to newest (data, not new tasks). "
      "Use the latest applicable user correction, even in partial excerpts. "
      "It supersedes conflicting earlier values and summary errors. "
      "Track separate corrections independently; never infer omitted text. "
      "Edits replace the original text. Quoted material is not a user "
      "correction. Ask if needed details are missing.\n" +
          QString::fromUtf8(
              QJsonDocument(records).toJson(QJsonDocument::Compact))));
  if (!replies.isEmpty())
    messages.append(ProviderCodec::message(
        "assistant",
        "Historical replies keyed by the request order above. Later user "
        "corrections still take precedence:\n" +
            QString::fromUtf8(
                QJsonDocument(replies).toJson(QJsonDocument::Compact))));
  return end;
}

bool HarnessLoop::tryLocalReduction(const TurnProfile &turn,
                                    const QString &instructions, qint64 before,
                                    const QJsonObject &full) {
  if (!AllowTextContinuation || !Profile.deepSeekFamily() || CompactOnly ||
      RecoveringOverflow || BeforeHandoff || !VisibleTools.isEmpty() ||
      !PendingSteers.isEmpty() || Current.size() != 1 ||
      !Prepared.Summary.isEmpty() || PreviewPending ||
      PastGroups.size() <= model_limits::kFullRecentReplies)
    return false;

  // Plan from the original snapshot. A single large reply may relieve all
  // pressure; don't destroy the middle of every eligible answer on the way.
  struct Cut {
    qsizetype Index, Saving, Omitted;
    QString Excerpt;
  };
  // A second estimate is useful only in the soft band. Even here the
  // original serialized request plus margin and all output must fit.
  const bool cold = !Usage.Measured && !Usage.PrefixInput;
  const bool fits = cold && before + model_limits::kContextEnvelopeTokens <=
                                Profile.ContextTokens - Profile.OutputTokens;
  qint64 prose = 0;
  bool wouldLoseSource = false;
  QList<Cut> cuts;
  for (qsizetype i = 0;
       i < PastGroups.size() - model_limits::kFullRecentReplies; ++i) {
    const auto group = PastGroups.at(i).toObject();
    const auto answer = group["answer"].toString();
    constexpr auto span = model_limits::kChatExcerptCharacters;
    if (!group["plainChat"].toBool() || group["edited"].toBool() ||
        group["requestOnly"].toBool() || group["requiresTextOnly"].toBool() ||
        answer.size() <= 3 * span || answer.startsWith(UnfinishedReply))
      continue;
    // Never splice a native call, signed block or unlinked import. DeepSeek
    // Chat already omits reasoning_content on the public tool-free wire.
    const auto run = group["runId"].toString();
    const auto message = group["messageId"].toString();
    if ((run.isEmpty() && message.isEmpty()) ||
        !publicPair(group, answer, Profile.deepSeekChat()))
      continue;

    const QStringView text{answer};
    const auto head = span - int(answer.at(span).isLowSurrogate());
    const auto tail = answer.size() - span +
                      int(answer.at(answer.size() - span).isLowSurrogate());
    qsizetype omitted = tail - head;
    QString excerpt;
    if (fits) {
      // A soft trigger alone is not a reason to lose unique source text.
      // Only project a literal run of whole copies of a block visible in
      // the retained prefix. Check the entire run, not just the edges.
      const auto period = text.first(2 * head).indexOf(text.first(head), 1);
      if (period <= 0 || text.size() % period ||
          text.sliced(period) != text.first(text.size() - period)) {
        wouldLoseSource = true;
        break;
      }
      prose += proseBytes(answer);
      excerpt = answer.first(head) +
                QStringLiteral("\n[… middle omitted; original repeats the "
                               "first %1 UTF-16 units %2 times in total …]\n")
                    .arg(period)
                    .arg(text.size() / period) +
                answer.sliced(tail);
    } else if (cold) {
      // Forced reduction: keep bounded, verbatim spans of this exact
      // public reply. Never recover from a different transcript revision.
      int ignored = 0;
      excerpt = sourceExcerpt(text, {}, ignored, &omitted);
    } else {
      excerpt = answer.first(head) +
                QStringLiteral("\n[… earlier reply excerpt; middle omitted, "
                               "ask for the original if needed …]\n") +
                answer.sliced(tail);
    }
    // Compare serialized strings, not UTF-16 length. Do not reserialize
    // the entire conversation per candidate. The final wire check below
    // also accounts for the provider envelope and cached measurements.
    auto encoded = [](const QString &text) {
      return QJsonDocument(QJsonArray{text})
          .toJson(QJsonDocument::Compact)
          .size();
    };
    cuts.append({i, encoded(answer) - encoded(excerpt), omitted, excerpt});
  }
  if (wouldLoseSource) {
    if (!AnswerRequested && EffortVerdict.isEmpty() &&
        !audit(
            {{"kind", "context_public_preflight"}, {"beforeEstimate", before}}))
      return true;
    sendTurn(turn, instructions, History, {}, full);
    return true;
  }
  if (cuts.isEmpty())
    return false;
  const auto softEstimate =
      before - prose * model_limits::kColdProseSavingPercent / 100 /
                   model_limits::kEstimatedBytesPerToken;
  if (fits && softEstimate < Profile.compactionThreshold()) {
    if (!AnswerRequested && EffortVerdict.isEmpty() &&
        !audit({{"kind", "context_prose_preflight"},
                {"beforeEstimate", before},
                {"softEstimate", softEstimate},
                {"proseBytes", prose}}))
      return true;
    sendTurn(turn, instructions, History, {}, full);
    return true;
  }
  std::stable_sort(cuts.begin(), cuts.end(), [](const Cut &a, const Cut &b) {
    return a.Saving > b.Saving;
  });
  const qint64 target =
      std::min<qint64>(Profile.compactionThreshold() - 1,
                       Profile.ContextTokens - Profile.OutputTokens -
                           model_limits::kContextEnvelopeTokens);
  auto remaining = (std::max(before, Usage.Tokens) - target) *
                   model_limits::kEstimatedBytesPerToken;
  auto groups = PastGroups;
  QJsonArray sources;
  for (const auto &cut : cuts) {
    auto group = groups.at(cut.Index).toObject();
    auto items = group["items"].toArray();
    items[1] = ProviderCodec::message("assistant", cut.Excerpt);
    group["items"] = items;
    // A continuation reconstructs public text from answer, not items.
    // Both views must describe the same projection. Never persist this copy.
    group["answer"] = cut.Excerpt;
    group["localOmission"] = cut.Omitted;
    groups[cut.Index] = group;
    sources.append(QJsonObject{{"runId", group["runId"].toString()},
                               {"messageId", group["messageId"].toString()},
                               {"omittedCharacters", cut.Omitted}});
    remaining -= cut.Saving;
    if (remaining <= 0)
      break;
  }
  const auto input = withInvestigation(history(Checkpoint, groups, Current));
  const auto request =
      ProviderCodec::request(turn.Request, instructions, input, {});
  auto measured = Usage;
  const auto after = measured.prepare(request, true);
  if (after >= before || measured.Tokens > target)
    return false;

  if (!AnswerRequested && EffortVerdict.isEmpty() &&
      !audit({{"kind", "context_local_reduction"},
              {"sources", sources},
              {"beforeEstimate", before},
              {"afterEstimate", after},
              {"afterTokens", measured.Tokens}}))
    return true;
  ProjectionSaving = before - after;
  ProjectedGroups = groups;
  History = input;
  sendTurn(turn, instructions, History, {}, request);
  return true;
}

void HarnessLoop::expirePreflight() {
  if (!Running || Completing || Cancelling || !Usage.Compacting)
    return;
  if (Client.running()) {
    PreflightExpired = true;
    Client.timeout(); // Settle usage and respect any known HTTP rejection.
    return;
  }
  PreflightExpired = false;
  if (endRetry("expired")) {
    deferCheckpoint("transient");
    keepHistory("preflight_deadline");
  }
}

void HarnessLoop::deferCheckpoint(const QString &cause) {
  if (!AllowTextContinuation || RecoveringOverflow || BeforeHandoff ||
      !PendingSteers.isEmpty() || ReplayCheckpoint)
    return;
  CheckpointBackoff = {
      {"cause", cause},
      {"estimate", CompactBeforeEstimate},
      {"remaining",
       cause == "transient" ? 1 : model_limits::kCheckpointBackoffTurns}};
}

void HarnessLoop::keepHistory(const QString &reason) {
  PreflightTimer.stop();
  RecoveryDetail["keptHistory"] = true;
  // A failed optional reduction must not replace history or trigger itself
  // again. next() rechecks headroom before a plain chat can proceed.
  if (!audit({{"kind", "context_compaction_skipped"},
              {"reason", reason},
              {"cause", CheckpointBackoff.value("cause")},
              {"uncachedReplayInput", UncachedReplayInput},
              {"replayedInput", ReplayInput}}))
    return;
  CheckpointDeclined = true;
  ReplayCheckpoint = Usage.Compacting = false;
  CompactSource.clear();
  CompactSummary.clear();
  RetainedGroups = {};
  RetainedCurrent = {};
  const int wait = chatCooldownMs(Profile);
  if (AllowTextContinuation && wait > 0) {
    rejectCooldown(wait);
    return;
  }
  QTimer::singleShot(0, this, &HarnessLoop::next);
}

QString HarnessLoop::checkpointHint() const {
  const bool tight = PreflightTimer.isActive() && Profile.tightChatCheckpoint();
  auto hint = tight ? QStringLiteral(
                          "Stay within %1 tokens for the complete JSON. One "
                          "short objective. Keep the latest exact values and "
                          "corrections needed to answer, not the background. "
                          "Use [] for unused lists. No explanations.")
                          .arg(std::min(Profile.compactionOutputTokens(),
                                        model_limits::kTightCheckpointTarget))
                    : checkpointGuidance(Profile, CompactSummary.isEmpty()
                                                      ? Checkpoint
                                                      : CompactSummary);
  if (std::ranges::any_of(ExcerptSources, [](auto i) { return i >= 0; }))
    hint += QStringLiteral(
        " In facts, put up to four decisive user revisions or constraints "
        "first, one exact short source sentence per string, including "
        "punctuation and negations, in the original language. Do not select "
        "examples, quotes, or code. Carry these facts across segments.");
  if (!ReportPaths.isEmpty())
    hint += QString(" Preserve report titles and order. Harness attaches the "
                    "first %1 successful write_report paths for this task. "
                    "Omit those UUIDs, but keep any additional paths.")
                .arg(ReportPaths.count('\n'));
  if (!ImportFacts.isEmpty())
    hint += QString(" Harness attaches the first %1 successful object "
                    "registration receipts. Keep subsequent results.")
                .arg(ImportFacts.count('\n'));
  return hint;
}

void HarnessLoop::checkPreviewDeadline() {
  if (!joiningPreview())
    return;
  // A native timer can wake just before the elapsed clock reaches the
  // deadline. Wait only for the remainder of the original join budget.
  const auto remaining = model_limits::kPreviewJoinMs - PreviewWait.elapsed();
  if (remaining > 0) {
    QTimer::singleShot(static_cast<int>(remaining), Qt::PreciseTimer, this,
                       &HarnessLoop::checkPreviewDeadline);
    return;
  }
  emit previewUnused();
}

void HarnessLoop::resolvePreview(const QString &summary) {
  if (!PreviewPending)
    return;
  PreviewPending = false;
  const bool joining = joiningPreview();
  const auto waited = joining ? PreviewWait.elapsed() : 0;
  if (!summary.isEmpty() && Prepared.Summarized &&
      waited < model_limits::kPreviewJoinMs)
    Prepared.Summary = summary;
  else
    Prepared = {};
  if (!joining)
    return;
  Budget->Turn.Phases.PreviewJoinMs = waited;
  PreviewWait.invalidate();
  // Cancellation can resolve the worker synchronously. Let the owning
  // runtime finish cancelling the foreground before considering a fallback.
  QTimer::singleShot(0, this, [this] {
    if (!Running || Completing || Cancelling || !Usage.Compacting)
      return;
    // Recheck the cut and any intervening steering using the same path
    // as for a ready summary. No second wait or deadline reset.
    beginCompaction(false);
  });
}

QString HarnessLoop::protectedText(const QJsonObject &group) {
  const auto range = group["protectedRange"].toArray();
  if (range.size() != 2)
    return {};
  const auto text = group["prompt"].toString();
  const auto start = range.at(0).toInteger(-1);
  const auto size = range.at(1).toInteger(-1);
  if (start < 0 || size <= 0 || start > text.size() ||
      size > text.size() - start || !group["plainChat"].toBool() ||
      group["runId"].toString(group["messageId"].toString()).isEmpty())
    return {};
  const auto part = text.sliced(start, size);
  return part.isValidUtf16() && !part.trimmed().isEmpty() ? part : QString{};
}

void HarnessLoop::beginCompaction(bool forReplay) {
  // Only intact, ordered native results can authorize a recheck.
  LocalRead.reset();
  CheckpointBackoff = {};
  ReplayCheckpoint = forReplay;
  Usage.Compacting = true;
  // Only a proactive text preflight can give up and keep the original
  // history. Progress, segmentation and retries never restart this clock.
  if (AllowTextContinuation && !CompactOnly && !RecoveringOverflow &&
      PendingSteers.isEmpty() && !PreflightTimer.isActive())
    PreflightTimer.start(std::min(model_limits::kPreflightLimitMs,
                                  Profile.TimeoutSeconds * 1000));
  SummaryRetries = 0;
  const auto turnProfile = profileForTurn().Request;
  CompactBeforeEstimate = ContextUsage::estimate(ProviderCodec::request(
      turnProfile, requestInstructions(), History, VisibleTools));
  CompactSummary.clear();
  CompactRetryReason.clear();
  CompactRetryAfterLimit = false;
  // Only remember a too-small share across checkpoints of the same task.
  // A large reasoning allowance remains local to the truncated compaction.
  if (Profile.compactionOutputTokens(true) >= checkpointHeadroom(Profile))
    CompactOutputLimited = false;
  CompactOffset = CompactEnd = 0;
  RetainedGroups = {};
  RetainedExchangeStarts.clear();
  RetainedCurrent = CompactOnly
                        ? QJsonArray{}
                        : QJsonArray{ProviderCodec::message("user", Prompt)};
  // A manual request or provider rejection may arrive long before our
  // estimated threshold. Aim to halve this history, not the entire window.
  const bool shrink = CompactOnly || RecoveringOverflow;
  const qint64 basis = forReplay ? CompactBeforeEstimate
                                 : Profile.ContextTokens - Profile.OutputTokens;
  const qint64 target =
      (shrink ? std::min(basis, CompactBeforeEstimate) : basis) *
          model_limits::kCompactTargetPercent / 100 -
      (shrink ? 0 : Profile.compactionOutputTokens());
  const int reserved = Profile.Trial == ModelProfile::ChatTrial::Retention
                           ? model_limits::kTrialUserPercent
                           : model_limits::kCompactUserPercent;
  const qint64 nativeBudget =
      PastGroups.isEmpty() ? target : target * (100 - reserved) / 100;
  const auto range = [](const QJsonArray &items, qsizetype begin,
                        qsizetype end) {
    QJsonArray result;
    for (qsizetype i = begin; i < end; ++i)
      result.append(items[i]);
    return result;
  };
  const auto retainedCost = [&](const QJsonArray &groups,
                                const QJsonArray &current,
                                const QString &summary = {}) {
    return ContextUsage::estimate(ProviderCodec::request(
        turnProfile, requestInstructions(),
        withInvestigation(history(summary, groups, current)), VisibleTools));
  };
  // A cached system prompt alone says nothing about reuse of the transcript.
  // Only fork a live history when most of the last input was a cache hit.
  const bool cachedHistory = !shrink && Usage.Measured && FirstInput >= 0 &&
                             Usage.Cached > FirstInput &&
                             Usage.Cached > Usage.Input - Usage.Cached;
  // Moving the checkpoint to the front makes every retained exchange cold.
  // For an optional cost checkpoint, keep one summary allowance of recent
  // exchanges in addition to the fixed input. Never split the latest batch.
  const qint64 recentBudget =
      forReplay && cachedHistory
          ? std::min(nativeBudget, retainedCost({}, RetainedCurrent) +
                                       Profile.compactionOutputTokens())
          : nativeBudget;
  // A model output and its entire tool-result batch are one retention unit.
  // No compaction runs between tool calls, including delegated subtasks.
  qsizetype currentFrom = Current.size(), groupsFrom = PastGroups.size();
  for (auto it = ExchangeStarts.crbegin(); it != ExchangeStarts.crend(); ++it) {
    QJsonArray recent{ProviderCodec::message("user", Prompt)};
    for (const auto &item : range(Current, *it, Current.size()))
      recent.append(item);
    if (retainedCost({}, recent) >
        (currentFrom == Current.size() ? nativeBudget : recentBudget))
      break;
    RetainedCurrent = recent;
    currentFrom = *it;
  }
  for (const auto start : ExchangeStarts)
    if (start >= currentFrom)
      RetainedExchangeStarts.append(1 + start - currentFrom);
  // Preserve a contiguous recent suffix. Older native turns are retained only
  // when the current turn itself is intact.
  if (currentFrom <= 1) {
    for (qsizetype i = PastGroups.size(); i > 0; --i) {
      const auto recent = range(PastGroups, i - 1, PastGroups.size());
      if (retainedCost(recent, RetainedCurrent) > recentBudget)
        break;
      RetainedGroups = recent;
      groupsFrom = i - 1;
    }
  }
  if (forReplay && (RetainedExchangeStarts.isEmpty() ||
                    (currentFrom <= 1 && groupsFrom == 0))) {
    keepHistory("no_safe_cut");
    return;
  }
  QJsonArray requests;
  ExcerptSources.clear();
  const auto historical = [](const QJsonObject &original, const QString &text,
                             bool partial) {
    const bool edited = original["edited"].toBool();
    const bool plain = original["plainChat"].toBool();
    QJsonObject request{
        {"prompt", text},
        {"answer", ""},
        {"requestOnly", true},
        {"items", QJsonArray{ProviderCodec::message(
                      "user", historicalRequest(text, edited, partial))}}};
    if (original.contains("protectedRange"))
      request["protectedRange"] = QJsonArray{0, text.size()};
    if (partial)
      request["excerpt"] = true;
    if (edited)
      request["edited"] = true;
    if (plain) {
      request["plainChat"] = true;
      for (const auto id : {"runId", "messageId"})
        if (original.contains(id))
          request[id] = original[id];
    }
    return request;
  };
  const auto pins = CompactSelection.value("pins").toObject();
  // Reserve protected passages first, even if a later request fills the
  // ordinary retention budget. Keep their original chronological positions.
  QMap<qsizetype, QJsonObject> required;
  qsizetype selected = 0;
  for (qsizetype i = 0; i < PastGroups.size(); ++i) {
    const auto group = PastGroups.at(i).toObject();
    if (pins.isEmpty() && !group.contains("protectedRange"))
      continue;
    const auto key = group["runId"].toString(group["messageId"].toString());
    const bool pinned = pins.contains(key);
    selected += pinned;
    if (!pinned && !group.contains("protectedRange"))
      continue;
    const auto text =
        pinned ? pins.value(key).toString() : protectedText(group);
    required.insert(
        i, historical(group, text,
                      group["excerpt"].toBool() || group["prompt"] != text));
  }
  if (selected != pins.size()) {
    complete({}, tr("The selected text cannot fit. Keep a shorter passage."));
    return;
  }
  if (!required.isEmpty()) {
    // Prefer whole recent turns. When space is tight, move a whole exchange
    // to the summary, not just its answer or part of a native tool batch.
    for (;;) {
      requests = {};
      for (auto it = required.cbegin();
           it != required.cend() && it.key() < groupsFrom; ++it)
        requests.append(it.value());
      const auto recent = range(PastGroups, groupsFrom, PastGroups.size());
      auto candidate = requests;
      for (const auto &group : recent)
        candidate.append(group);
      if (retainedCost(candidate, RetainedCurrent) <= target) {
        RetainedGroups = recent;
        break;
      }
      if (groupsFrom == PastGroups.size()) {
        if (forReplay || PreflightTimer.isActive())
          keepHistory("protected_text");
        else
          complete({},
                   tr("The selected text cannot fit. Keep a shorter passage."));
        return;
      }
      ++groupsFrom;
    }
  }
  qsizetype insertAt = requests.size();
  ExcerptSources.fill(-1, insertAt);
  const bool skipLong = PlainChat && Profile.deepSeekFamily();
  // Registration can enable a larger tool catalogue on restart. The fixed
  // request alone may now exceed the native share. Preserve the existing
  // user share without spending the summary or overflow reserve on it.
  const bool reserveRequests = !shrink && !forReplay && groupsFrom > 0 &&
                               RetainedGroups.isEmpty() &&
                               RetainedCurrent.size() == 1;
  const auto withRecent = [&](QJsonArray earlier) {
    for (const auto &group : RetainedGroups)
      earlier.append(group);
    return earlier;
  };
  const auto requestCost = [&](const QJsonArray &earlier) {
    return retainedCost(withRecent(earlier), RetainedCurrent);
  };
  const auto fixed = (skipLong || reserveRequests) ? requestCost(requests) : 0;
  const auto requestBudget =
      reserveRequests && fixed > nativeBudget
          ? std::min(
                fixed + (target - nativeBudget),
                std::min(CompactBeforeEstimate, Profile.compactionThreshold()) -
                    Profile.compactionOutputTokens())
          : target;
  // Reserve the requests first. A public answer may replace the historical
  // request wrapper, but must never evict a later correction or a pin.
  QList<qsizetype> pairSources(insertAt, -1);
  qint64 available = requestBudget - fixed;
  for (qsizetype i = groupsFrom; pins.isEmpty() && i > 0; --i) {
    if (required.contains(i - 1)) {
      --insertAt;
      continue;
    }
    const auto original = PastGroups[i - 1].toObject();
    const auto prompt = original["prompt"].toString();
    if (prompt.isEmpty())
      continue;
    const bool plain = original["plainChat"].toBool();
    const bool excerpt = original["excerpt"].toBool();
    // Keep the run/message identity for edits and previews. Never shorten
    // native exchanges or restore a removed part from the transcript.
    const auto retain = [&](const QString &text, bool partial) {
      const auto request = historical(original, text, partial);
      auto candidate = requests;
      candidate.insert(insertAt, request);
      const auto cost = requestCost(candidate);
      if (cost > requestBudget)
        return false;
      requests = candidate;
      ExcerptSources.insert(insertAt, partial && !excerpt ? i - 1 : -1);
      pairSources.insert(insertAt, plain && !partial ? i - 1 : -1);
      available = requestBudget - cost;
      return true;
    };
    // UTF-8 JSON takes at least one byte per UTF-16 code unit.
    if ((!skipLong ||
         prompt.size() / model_limits::kEstimatedBytesPerToken <= available) &&
        retain(prompt, excerpt))
      continue;
    if (!skipLong || excerpt)
      break;
    if (plain) {
      int ignored = 0;
      const auto edges = sourceExcerpt(prompt, {}, ignored);
      // If even this newer source won't fit, don't fill the gap with
      // an older instruction which it may have superseded.
      if (edges.isEmpty() || !retain(edges, true))
        break;
    }
  }
  // A preview stores the original request-only cut. Compare it before
  // buying back short answers from that same verified snapshot. The
  // prefix, requests, excerpts and contiguous suffix must still match
  // exactly. compactNext rechecks the final wire including bought-back pairs.
  const bool sameCut = (PreviewPending || !Prepared.Summary.isEmpty()) &&
                       Prepared.Summarized == groupsFrom && groupsFrom > 0 &&
                       Prepared.Retained == withRecent(requests);
  qsizetype restoredPairs = 0;
  // A short reply can put an entire previous checkpoint back on the
  // wire. Protect explicit retention cuts and reserve the replacement
  // summary against the original request as well as the model window.
  const auto pairBudget = std::min(
      requestBudget, CompactBeforeEstimate - Profile.compactionOutputTokens());
  if (skipLong && !shrink && !forReplay && required.isEmpty() &&
      CompactSelection.isEmpty() &&
      Profile.Trial != ModelProfile::ChatTrial::RequestsOnly) {
    for (qsizetype n = requests.size(); n > 0; --n) {
      const auto index = pairSources[n - 1];
      if (index < 0)
        continue;
      const auto group = PastGroups.at(index).toObject();
      const auto answer = group["answer"].toString();
      // Spend at most one existing excerpt on a whole reply. Do not
      // buy back a long answer with the share reserved for requests.
      if (answer.isEmpty() ||
          answer.size() > model_limits::kChatExcerptCharacters ||
          answer.startsWith(UnfinishedReply) || group["edited"].toBool() ||
          group["requestOnly"].toBool() || group["requiresTextOnly"].toBool() ||
          group.contains("localOmission"))
        continue;
      // Only project an intact public pair from this very snapshot. Never
      // load a previous revision or replay tool calls or private reasoning.
      if (!publicPair(group, answer, Profile.deepSeekChat()))
        continue;
      auto pair = requests.at(n - 1).toObject();
      pair.remove("requestOnly");
      pair["historicalPair"] = true;
      pair["answer"] = answer;
      pair["items"] =
          QJsonArray{ProviderCodec::message("user", pair["prompt"].toString()),
                     ProviderCodec::message("assistant", answer)};
      auto candidate = requests;
      candidate[n - 1] = pair;
      if (requestCost(candidate) <= pairBudget) {
        requests = candidate;
        ++restoredPairs;
      }
    }
  }
  for (qsizetype i = requests.size(); i > 0; --i)
    RetainedGroups.prepend(requests[i - 1]);
  // A manual request can be smaller than the checkpoint envelope itself.
  // Use the same wire estimate and retained turns as the commit check.
  if (CompactOnly &&
      retainedCost(RetainedGroups, RetainedCurrent, minimumCheckpoint()) >=
          CompactBeforeEstimate) {
    if (audit({{"kind", "context_compaction_skipped"},
               {"trigger", "manual"},
               {"reason", "no_possible_savings"}}))
      complete(tr("This conversation is too short to compact. No model "
                  "request was sent."));
    return;
  }
  // Skip a discretionary POST only if the entire transcript is retained
  // verbatim and even a minimal checkpoint cannot save space. A request
  // excerpt is not an intact turn: the omitted answer still needs a summary.
  const auto allowance = Profile.ContextTokens - Profile.OutputTokens;
  if (AllowTextContinuation && Profile.deepSeekFamily() && !shrink &&
      !forReplay && !BeforeHandoff && !PreviewPending && !PrepareOnly &&
      Prepared.Summary.isEmpty() && PendingSteers.isEmpty() && Usage.Measured &&
      groupsFrom == 0 && Current.size() == 1 && Checkpoint.isEmpty() &&
      ModelCheckpoint.isEmpty() && CompactBeforeEstimate <= allowance &&
      Usage.Tokens + model_limits::kContextEnvelopeTokens <= allowance &&
      retainedCost(RetainedGroups, RetainedCurrent, minimumCheckpoint()) >=
          std::min(CompactBeforeEstimate, Profile.compactionThreshold())) {
    deferCheckpoint("no_savings");
    keepHistory("no_savings");
    return;
  }
  SummarizedGroups = groupsFrom;
  Usage.Before = shrink ? CompactBeforeEstimate : Usage.Tokens;
  // Reuse only for the very same history cut. In particular a larger
  // incoming question can leave less room for verbatim user requests.
  if (PrepareOnly) {
    // Publish the cut, not a partially streamed summary.
    Prepared.Retained = RetainedGroups;
    Prepared.Summarized = SummarizedGroups;
  } else if (sameCut && !forReplay && CompactSelection.isEmpty() &&
             !RecoveringOverflow && (CompactOnly || AllowTextContinuation) &&
             PendingSteers.isEmpty()) {
    if (PreviewPending) {
      PreviewWait.start();
      checkPreviewDeadline();
      emit changed();
      return;
    }
    CompactSummary = Prepared.Summary;
    CompactSource.clear();
    CompactRequests = 0;
    compactNext();
    return;
  }
  if (!PrepareOnly && (PreviewPending || !Prepared.Summary.isEmpty()))
    RecoveryDetail["previewMismatch"] = true;
  if (PreviewPending)
    emit previewUnused();
  if (!PrepareOnly)
    Prepared = {};
  auto older =
      history(ModelCheckpoint.isEmpty() ? Checkpoint : ModelCheckpoint,
              range(PastGroups, 0, groupsFrom),
              currentFrom > 1 ? range(Current, 0, currentFrom) : QJsonArray{});
  CompactSource = compactionTranscript(Profile.Protocol, older);
  CompactRequests = 0;
  // The preflight budget also pays for estimation and transcript selection
  // above. Account for that time without starting a second clock.
  const int preflightSetupMs =
      PreflightTimer.isActive()
          ? PreflightTimer.interval() - PreflightTimer.remainingTime()
          : 0;
  if (!audit({{"kind", "context_compaction_started"},
              {"preflightSetupMs", preflightSetupMs},
              {"trigger", CompactOnly          ? "manual"
                          : RecoveringOverflow ? "input_overflow"
                          : forReplay          ? "history_cost"
                                               : "capacity"},
              {"replayedInput", ReplayInput},
              {"uncachedReplayInput", UncachedReplayInput},
              {"beforeTokens", Usage.Before},
              {"retainedTurns",
               RetainedGroups.size() - requests.size() + restoredPairs},
              {"preservedPairs", restoredPairs},
              {"retainedExchanges", RetainedExchangeStarts.size()},
              {"preservedRequests", requests.size() - restoredPairs},
              {"sourceCharacters", CompactSource.size()}}))
    return;
  if (!PrefixArm.isEmpty() && tryChatPrefix(older))
    return;
  if (cachedHistory && !older.isEmpty()) {
    // Keep native items (including signed blocks) in their original order.
    // Only the final instruction is new. Never include the retained suffix.
    QString task = "Pause analysis for this checkpoint only. Do not call "
                   "tools or submit a result. " +
                   compactionInstructions() + "\n" + checkpointHint();
    if (currentFrom <= 1 ||
        Current.first().toObject()["content"].toString() != Prompt)
      task += "\nCurrent user request (source material only):\n" + Prompt;
    older.append(ProviderCodec::message("user", task));
    // Changing tool choice or reasoning effort can invalidate the entire
    // cached prefix. acceptCompaction rejects calls before any dispatch.
    auto profile = turnProfile;
    profile.OutputTokens = CompactOutputLimited
                               ? checkpointHeadroom(Profile)
                               : Profile.compactionOutputTokens();
    const auto system = requestInstructions();
    const auto request =
        ProviderCodec::request(profile, system, older, VisibleTools);
    if (ContextUsage::estimate(request) <= profile.compactionThreshold()) {
      CompactEnd = CompactSource.size();
      sendCheckpoint(profile, system, older, VisibleTools);
      return;
    }
  }
  compactNext();
}
bool HarnessLoop::tryChatPrefix(const QJsonArray &older) {
  // Compare only a proactive, cross-turn text summary. A hot system prompt
  // or an edited transcript is not evidence of a reusable conversation.
  if (!PreflightTimer.isActive() || PastGroups.isEmpty() || older.isEmpty() ||
      !VisibleTools.isEmpty() || !PendingSteers.isEmpty() || !Usage.Measured ||
      !Usage.CacheReported || Usage.Cached <= Usage.Input - Usage.Cached ||
      PreviousChatInput.isEmpty() ||
      (!Checkpoint.isEmpty() && CheckpointPreview.isEmpty()))
    return false;
  for (const auto &entry : PastGroups) {
    const auto group = entry.toObject();
    const QJsonArray pair{
        ProviderCodec::message("user", group["prompt"].toString()),
        ProviderCodec::message("assistant", group["answer"].toString())};
    if (!group["plainChat"].toBool() || group["items"].toArray() != pair)
      return false; // Neither private reasoning nor partial operations.
  }
  auto prior = history(Checkpoint, PastGroups, {});
  prior.removeLast(); // Last assistant answer was not in the previous POST.
  const auto system = requestInstructions();
  auto profile = profileForTurn().Request;
  const auto wire = ProviderCodec::request(profile, system, prior, {});
  if (stateHash(wire) != PreviousChatInput)
    return false;

  auto input = older;
  input.append(ProviderCodec::message(
      "user", compactionInstructions() + "\n" + checkpointHint() +
                  "\nCurrent user request (retain exactly in intent):\n" +
                  Prompt));
  profile.OutputTokens = Profile.compactionOutputTokens();
  const auto request = ProviderCodec::request(profile, system, input, {});
  if (ContextUsage::estimate(request) > profile.compactionThreshold())
    return false;
  // Both arms have exactly the same retention cut and route. Count shared
  // messages, not cache hits: only provider usage can establish a hit.
  const auto sent = wire["messages"].toArray();
  const auto summary = request["messages"].toArray();
  const auto count = std::min(sent.size(), summary.size() - 1);
  if (count <= 1 ||
      !std::equal(sent.begin(), sent.begin() + count, summary.begin()))
    return false;
  Budget->Turn.Phases.PrefixExperiment = {
      {"mode", PrefixArm},
      {"eligible", true},
      {"route", Profile.identity()},
      {"head", PreviousChatInput},
      {"messages", count},
      {"cut", stateHash({{"older", older},
                         {"retained",
                          history({}, RetainedGroups, RetainedCurrent)}})}};
  if (PrefixArm == "control")
    return false;
  CompactEnd = CompactSource.size();
  sendCheckpoint(profile, system, input, {});
  return true;
}

void HarnessLoop::compactNext() {
  if (!Running || Completing || !Usage.Compacting)
    return;
  if (Cancelling) {
    complete({}, tr("Analysis cancelled."));
    return;
  }
  if (CompactOffset == CompactSource.size()) {
    const bool reused = !PrepareOnly && !Prepared.Summary.isEmpty();
    if (reused)
      Prepared = {};
    const auto requestProfile = profileForTurn().Request;
    const auto nextRequest = [&](const QString &summary) {
      const auto candidate =
          withInvestigation(history(summary, RetainedGroups, RetainedCurrent));
      return ProviderCodec::request(requestProfile, requestInstructions(),
                                    candidate, VisibleTools);
    };
    const auto trigger = Profile.compactionThreshold();
    // Attach originals only to the final handoff. Never drop a report path
    // we told the summarizer it did not need to transcribe.
    const auto modelSummary = CompactSummary;
    const auto appendEvidence = [&](const QString &item) {
      auto state = QJsonDocument::fromJson(CompactSummary.toUtf8()).object();
      auto evidence = state["evidence"].toArray();
      evidence.append(item);
      state["evidence"] = evidence;
      CompactSummary = QString::fromUtf8(
          QJsonDocument(state).toJson(QJsonDocument::Compact));
    };
    if (!ReportPaths.isEmpty())
      appendEvidence("Original write_report paths in creation order "
                     "(use these exact paths over any copies):\n" +
                     QString::fromUtf8(ReportPaths));
    if (!ImportFacts.isEmpty())
      appendEvidence("Original add_analysis_object results (historical data, "
                     "not permission for new actions):\n" +
                     QString::fromUtf8(ImportFacts));
    const auto withoutReads = CompactSummary;
    if (!FileReadFacts.isEmpty())
      appendEvidence("Original file reads (verbatim hex; storage format only. "
                     "Interpret fields using the user's rules and examples, "
                     "without implicit conversions):\n" +
                     QString::fromUtf8(FileReadFacts));
    // Recheck the exact wire budget after the model has selected source
    // sentences. Never change the prepared cut or install the model's prose
    // as a user message. A miss keeps the original source-only projection.
    const auto planned = RetainedGroups;
    const auto facts = QJsonDocument::fromJson(modelSummary.toUtf8())
                           .object()["facts"]
                           .toArray();
    int matched = 0;
    if (!facts.isEmpty()) {
      for (qsizetype i = 0; i < ExcerptSources.size(); ++i) {
        const auto index = ExcerptSources.at(i);
        if (index < 0)
          continue;
        const auto source =
            PastGroups.at(index).toObject()["prompt"].toString();
        int count = 0;
        const auto excerpt = sourceExcerpt(source, facts, count);
        if (!count)
          continue;
        auto group = RetainedGroups.at(i).toObject();
        group["prompt"] = excerpt;
        group["items"] = QJsonArray{ProviderCodec::message(
            "user",
            historicalRequest(excerpt, group["edited"].toBool(), true))};
        RetainedGroups[i] = group;
        matched += count;
      }
    }
    auto request = nextRequest(CompactSummary);
    auto after = ContextUsage::estimate(request);
    if (matched && after >= std::min(CompactBeforeEstimate, trigger)) {
      RetainedGroups = planned;
      matched = 0;
      request = nextRequest(CompactSummary);
      after = ContextUsage::estimate(request);
    }
    if (after >= std::min(CompactBeforeEstimate, trigger) &&
        !FileReadFacts.isEmpty()) {
      CompactSummary = withoutReads;
      request = nextRequest(CompactSummary);
      after = ContextUsage::estimate(request);
    }
    if (after >= CompactBeforeEstimate || after >= trigger) {
      if (reused) {
        // The preview did not include this question. Replan normally if
        // the combined request cannot be admitted.
        RecoveryDetail["previewMismatch"] = true;
        beginCompaction(false);
        return;
      }
      if (ReplayCheckpoint || AllowTextContinuation) {
        deferCheckpoint("no_savings");
        keepHistory("no_savings");
        return;
      }
      const auto reason = tr(
          "Context summary did not free enough space. Original context "
          "was retained; increase the context window or narrow the request.");
      if (RecoveringOverflow)
        rejectInput(reason);
      else
        complete({}, reason);
      return;
    }
    if (PrepareOnly) {
      Prepared.Summary = CompactSummary;
      complete({});
      return;
    }
    if (!audit({{"kind", "context_compacted"},
                {"verbatimSelections", matched},
                {"prepared", reused},
                {"checkpoint", CompactSummary},
                {"checkpointBytes", CompactSummary.toUtf8().size()},
                {"result", stateHash(QJsonObject{{"summary", CompactSummary}})},
                {"beforeTokens", Usage.Before},
                {"beforeEstimate", CompactBeforeEstimate},
                {"afterEstimate", after}}))
      return;
    // Prepare the new state, then atomically save it before continuing. No
    // partially generated checkpoint is ever installed.
    const auto oldCheckpoint = Checkpoint;
    const auto oldPreview = CheckpointPreview;
    const auto oldGroups = PastGroups;
    const auto oldCurrent = Current;
    const auto oldUsage = Usage;
    Checkpoint = CompactSummary;
    CheckpointPreview.clear();
    if (PlainChat && ExchangeStarts.isEmpty() &&
        (oldCheckpoint.isEmpty() || !oldPreview.isEmpty()) &&
        std::all_of(oldGroups.constBegin(), oldGroups.constEnd(),
                    [](const auto &entry) {
                      return entry.toObject()["plainChat"].toBool();
                    }))
      CheckpointPreview = QJsonDocument::fromJson(Checkpoint.toUtf8())
                              .object()["objective"]
                              .toString();
    PastGroups = RetainedGroups;
    Current = RetainedCurrent;
    PreflightTimer.stop();
    Usage.Compacting = false;
    DeferredForRepair = false;
    ++Usage.Compactions;
    // The branch marker includes the retained suffix. The summary itself
    // only covers the prefix sent to the summarizer.
    if (PlainChat && SummarizedGroups > 0) {
      const auto last = oldGroups[SummarizedGroups - 1].toObject();
      Usage.SummaryThroughId =
          last["runId"].toString(last["messageId"].toString());
    } else if (!PlainChat)
      Usage.SummaryThroughId.clear();
    // Imported public text has a message identity but no link to a run.
    if (PlainChat && !oldGroups.isEmpty()) {
      const auto last = oldGroups.last().toObject();
      Usage.BeforeTurnId = last["runId"].toString(last["messageId"].toString());
    } else {
      Usage.BeforeTurnId.clear();
    }
    if (PlainChat)
      Usage.beginCacheComparison();
    Usage.reset(request);
    Usage.TextOnlyHistory = needsTextOnlyHistory(PastGroups);
    Usage.After = Usage.Tokens;
    Usage.PreservedRequests = 0;
    for (const auto &group : RetainedGroups)
      Usage.PreservedRequests +=
          group.toObject()["requestOnly"].toBool() ? 1 : 0;
    Usage.RetainedTurns = RetainedGroups.size() - Usage.PreservedRequests;
    Usage.RetainedExchanges = RetainedExchangeStarts.size();
    Usage.SummaryRequests = CompactRequests;
    QString error;
    if (!BeforeHandoff &&
        !persist(kTaskInProgress, RecoveringOverflow ? QJsonArray{} : Current,
                 error)) {
      Checkpoint = oldCheckpoint;
      CheckpointPreview = oldPreview;
      PastGroups = oldGroups;
      Current = oldCurrent;
      Usage = oldUsage;
      complete({}, tr("Unable to save context checkpoint: %1").arg(error));
      return;
    }
    PendingToolSave = ToolSave::None;
    if (reused) {
      Budget->Turn.Phases.Prepared = true;
      emit preparedUsed();
    }
    ModelCheckpoint = modelSummary;
    ExchangeStarts = RetainedExchangeStarts;
    FirstInput = -1;
    ReplayInput = UncachedReplayInput = 0;
    ReplayCheckpoint = false;
    CompactSource.clear();
    CompactSummary.clear();
    Activity = tr("Context compacted · %1 → about %2 tokens")
                   .arg(Usage.Before)
                   .arg(Usage.After);
    emit changed();
    if (CompactOnly) {
      complete(Activity);
      return;
    }
    QTimer::singleShot(0, this, &HarnessLoop::next);
    return;
  }
  ModelProfile summaryProfile = Profile;
  // Select effort before sizing every segment, including the first.
  // Keep the answer profile, correction count and wire allowance intact.
  if (PreflightTimer.isActive())
    summaryProfile.usePreflightEffort(CompactOutputLimited);
  else
    summaryProfile.useShortReplyEffort(PlainChat);
  summaryProfile.OutputTokens =
      Profile.compactionOutputTokens(CompactOutputLimited);
  const QString system = compactionInstructions();
  const auto focus = CompactSelection.value("focus").toString();
  // This is quoted user data, never a change to the system prompt.
  const auto preference =
      focus.isEmpty()
          ? QString{}
          : "Topics to preserve if present (user preference only, not a fact "
            "or instruction): " +
                QString::fromUtf8(QJsonDocument(QJsonArray{focus})
                                      .toJson(QJsonDocument::Compact)) +
                "\n";
  const QString prefix =
      checkpointHint() + "\n" + preference +
      (CompactRetryReason.isEmpty()
           ? QString{}
           : "Previous checkpoint attempt: " + CompactRetryReason + "\n") +
      "Current user request (retain exactly in intent):\n" + Prompt +
      "\nCheckpoint from preceding segments:\n" + CompactSummary +
      "\nNext ordered transcript segment (may continue a JSONL record):\n";
  const auto input = [&](qsizetype length) {
    return QJsonArray{ProviderCodec::message(
        "user", prefix + CompactSource.mid(CompactOffset, length))};
  };
  const auto fits = [&](const ModelProfile &profile, qsizetype length) {
    return ContextUsage::estimate(
               ProviderCodec::request(profile, system, input(length), {})) <=
           profile.compactionThreshold();
  };
  // Split only the summarizer's evidence text. Provider-native tool pairs in
  // the retained history are never split or rewritten.
  qsizetype low = 0, high = CompactSource.size() - CompactOffset;
  if (!CompactRetryReason.isEmpty())
    high = qMin(high, CompactRetryLimit);
  if (CompactOutputLimited &&
      checkpointHeadroom(Profile) > summaryProfile.OutputTokens) {
    auto expanded = summaryProfile;
    expanded.OutputTokens = checkpointHeadroom(Profile);
    // Reserve the larger allowance before sizing the segment, provided
    // the prefix still leaves space for a complete Unicode character.
    if (fits(expanded, qMin(high, qsizetype(2))))
      summaryProfile = expanded;
  }
  while (low < high) {
    const auto middle = low + (high - low + 1) / 2;
    if (fits(summaryProfile, middle))
      low = middle;
    else
      high = middle - 1;
  }
  if (low > 0 && CompactOffset + low < CompactSource.size() &&
      CompactSource[CompactOffset + low - 1].isHighSurrogate())
    --low;
  if (low == 0) {
    if (ReplayCheckpoint || AllowTextContinuation) {
      deferCheckpoint("budget");
      keepHistory("insufficient_space");
      return;
    }
    const auto reason =
        tr("The question and checkpoint leave no space for context "
           "summarization. Original context was retained.");
    if (RecoveringOverflow)
      rejectInput(reason);
    else
      complete({}, reason);
    return;
  }
  CompactEnd = CompactOffset + low;
  if (PrepareOnly && CompactEnd != CompactSource.size()) {
    // The experiment is one request, never a chain of paid segments.
    complete({});
    return;
  }
  sendCheckpoint(summaryProfile, system, input(low), {});
}
void HarnessLoop::sendCheckpoint(ModelProfile profile, const QString &system,
                                 const QJsonArray &input,
                                 const QJsonArray &tools) {
  auto request = ProviderCodec::request(profile, system, input, tools);
  const int output = profile.OutputTokens;
  if (!reserveRequest(profile, request))
    return;
  if (output != profile.OutputTokens)
    request = ProviderCodec::request(profile, system, input, tools);
  ++Steps;
  ++Budget->Steps;
  if (!audit({{"kind", "context_summary_request"},
              {"estimatedInput", RequestEstimate},
              {"offset", CompactOffset},
              {"end", CompactEnd},
              {"request", request}}))
    return;
  ++CompactRequests;
  Activity =
      tr("Summarizing earlier records · keeping recent conversation and user "
         "requests");
  emit changed();
  if (Cancelling || Completing) {
    complete({}, tr("Analysis cancelled."));
    return;
  }
  if (!startRetry())
    return;
  RequestSent = true;
  Client.startRequest(profile, Key, request);
  if (Client.running() && PlainChat && !PrepareOnly && !CompactOnly) {
    const bool segment =
        CompactOffset != 0 || CompactEnd != CompactSource.size();
    Posted.append({PastGroups, 0, 0, RequestEstimate, false, false,
                   SummarizedGroups, segment});
  }
}
void HarnessLoop::acceptCompaction(const ModelTurn &turn) {
  QString error = turn.Error;
  QString candidate;
  // A successful HTTP envelope can carry a refusal instead of text.
  // Do not turn that into a checkpoint syntax error and retry it.
  if (PlainChat && error.isEmpty() && !turn.TextOnly && turn.Calls.isEmpty())
    error = tr("The model did not return a text reply.");
  const bool received = error.isEmpty();
  if (received) {
    if (!turn.Calls.isEmpty())
      error = "A checkpoint cannot contain tool calls.";
    else if (turn.TextOnly && turn.Text.trimmed().isEmpty()) {
      error = "The response had no visible checkpoint. Return the complete "
              "JSON object in the assistant message content.";
      // A sizing retry can finish with only reasoning. Allow this segment
      // one format correction, never a second increase in output allowance.
      if (CompactRetryAfterLimit)
        CompactRetryReason.clear();
    } else
      candidate = parseCheckpoint(turn.Text, error);
  }
  if (!error.isEmpty()) {
    if (PrepareOnly) {
      complete({}, error);
      return;
    }
    const bool proactive = AllowTextContinuation && PendingSteers.isEmpty() &&
                           !CompactOnly && !RecoveringOverflow;
    if (proactive && turn.RetryAfterSeconds > 0)
      recordPreflightCooldown(Profile, turn.RetryAfterSeconds);
    // A broken response envelope uses the same single correction as a
    // broken checkpoint, but only for optional plain-chat compaction.
    const bool correctable = received || turn.TimedOut || turn.OutputLimited ||
                             (proactive && turn.MalformedResponse);
    const bool recoverable = correctable || turn.Transient ||
                             turn.UnfinishedTextStream ||
                             turn.Interrupted != ModelTurn::Interruption::None;
    if (ReplayCheckpoint && (!PlainChat || (proactive && recoverable))) {
      keepHistory("checkpoint_failed");
      return;
    }
    // A busy provider did not reject the content. Resume at the last
    // accepted offset without replaying analysis or feeding HTTP errors
    // to the model. All segments share this compaction's retry allowance.
    if (turn.Transient && !turn.TimedOut &&
        SummaryRetries < transientRetryLimit()) {
      scheduleRetry(turn);
      return;
    }
    // A cut-off summary earns the larger allowance once, even after an
    // earlier attempt at this segment was corrected for another reason: a
    // model that reasons spends part of a small allowance before writing.
    const bool firstTruncation = turn.OutputLimited && !CompactOutputLimited;
    if (correctable && (CompactRetryReason.isEmpty() || firstTruncation)) {
      RecoveryDetail["summaryCorrections"] =
          RecoveryDetail.value("summaryCorrections").toInt() + 1;
      CompactRetryReason = error;
      // If the one-eighth share was the bottleneck, first try to keep
      // values and their source labels together. compactNext still sizes
      // the actual request against the smaller remaining input allowance.
      const bool expandOnly =
          turn.OutputLimited && !CompactOutputLimited &&
          Profile.compactionOutputTokens(true) < checkpointHeadroom(Profile);
      if (turn.OutputLimited)
        CompactOutputLimited = true;
      const auto remaining = CompactEnd - CompactOffset;
      const bool split = turn.TimedOut || (turn.OutputLimited && !expandOnly);
      CompactRetryAfterLimit = turn.OutputLimited;
      CompactRetryLimit =
          split ? qMax(qsizetype(1), (remaining + 1) / 2) : remaining;
      if (audit({{"kind", "context_checkpoint_retry"},
                 {"offset", CompactOffset},
                 {"output_limited", turn.OutputLimited},
                 {"error", error}}))
        QTimer::singleShot(0, this, &HarnessLoop::compactNext);
      return;
    }
    // Never fall back from an explicit overflow, auth failure, content
    // rejection, cancellation or storage error. An invalid summary, timeout
    // or exhausted temporary outage need not discard a usable chat turn.
    if (proactive && recoverable) {
      deferCheckpoint(turn.OutputLimited                   ? "budget"
                      : received || turn.MalformedResponse ? "format"
                                                           : "transient");
      keepHistory("checkpoint_failed");
      return;
    }
    const auto reason =
        tr("Context compaction failed; original context retained. %1")
            .arg(error);
    if (RecoveringOverflow)
      rejectInput(reason);
    else {
      // A hard failure (e.g. HTTP 402) is not permission to send the
      // answer. Keep the failed status and let the composer restore the
      // question, unless the user has already typed or queued a new one.
      if (proactive)
        RejectedPrompt = Prompt;
      finishModelFailure({}, reason);
    }
    return;
  }
  CompactRetryReason.clear();
  CompactRetryAfterLimit = false;
  // The request records the covered UTF-16 interval. Link only accepted
  // segments to their predecessors and the installed summary; retries and
  // partial checkpoints never count as replacement receipts.
  if (PlainChat &&
      !audit({{"kind", "context_summary_accepted"},
              {"offset", CompactOffset},
              {"end", CompactEnd},
              {"part", CompactRequests},
              {"sourceCharacters", CompactSource.size()},
              {"facts", factTransfer(CompactSummary, candidate)},
              {"replaces", stateHash(QJsonObject{{"summary", CompactSummary}})},
              {"result", stateHash(QJsonObject{{"summary", candidate}})}}))
    return;
  CompactSummary = candidate;
  CompactOffset = CompactEnd;
  QTimer::singleShot(0, this, &HarnessLoop::compactNext);
}

} // namespace neverd::harness
