//===- HarnessInputController.cpp - Queued and steering input -------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
#include "ConversationTitle.h"
#include "HarnessController.h"
#include "ReplyVersions.h"
#include "models/ProviderCodec.h"
#include "project/ConversationInput.h"
#include "project/EvidenceStore.h"
#include "project/ImageStore.h"

#include <QDir>
#include <utility>

namespace neverd::harness {
namespace {
// Promote the captured input, not the current draft or the item now occupying
// its row. Persist the move before handing the prompt to the running loop.
bool steerQueued(const Project &project, ResearchRuntime &runtime,
                 QJsonObject previous, const QString &id, QString &error,
                 const auto &commit) {
  auto pending = previous["pendingInputs"].toArray();
  for (qsizetype i = 0; i < pending.size(); ++i) {
    const auto entry = pending.at(i).toObject();
    if (entry["id"] != id)
      continue;
    const auto input = ConversationInput::fromJson(entry, error);
    // A recovery request must run as a separate text-only turn.
    if (!input || input->TextRecovery ||
        !images::references(input->Context).isEmpty() ||
        input->ObjectId != runtime.selectedObjectId() ||
        !EvidenceStore::validateBindings(project, input->Context, error))
      return false;
    auto updated = previous;
    pending.removeAt(i);
    updated["pendingInputs"] = pending;
    input->appendSteer(updated);
    if (!commit(updated))
      return false;
    if (runtime.steer(input->Id, input->prompt(), error, input->Text))
      return true;
    // An audit write can still fail. Restore the original position and pause
    // state, without leaving a second copy in the transcript.
    commit(previous);
    return false;
  }
  return false;
}

// Resolve the captured ID again: the previous answer may have finished
// between painting a row and clicking it. Never edit the next row instead.
bool reviseQueue(QJsonObject &conversation, const QString &id,
                 const QString &action, const QString &text) {
  auto pending = conversation["pendingInputs"].toArray();
  for (qsizetype i = 0; i < pending.size(); ++i) {
    auto entry = pending.at(i).toObject();
    if (entry["id"] != id)
      continue;
    if (action == "pause") {
      conversation["queuePaused"] = true;
      return true;
    }
    if (action == "edit") {
      if (!conversation["queuePaused"].toBool() || text.trimmed().isEmpty())
        return false;
      entry["text"] = text;
      pending[i] = entry;
    } else if (action == "up" && i > 0) {
      pending.insert(i - 1, pending.takeAt(i));
    } else if (action == "down" && i + 1 < pending.size()) {
      pending.insert(i + 1, pending.takeAt(i));
    } else {
      return false;
    }
    conversation["pendingInputs"] = pending;
    return true;
  }
  return false;
}

// Stored as [question, reply, updates…]. Only delivered updates joined
// the model input, and in the same order in which they were accepted.
QList<qsizetype> turnInputs(const QJsonArray &messages, qsizetype replyIndex) {
  QList<qsizetype> inputs{replyIndex - 1};
  for (auto i = replyIndex + 1; i < messages.size(); ++i) {
    const auto update = messages.at(i).toObject();
    if (update["inputKind"] != "steer")
      break;
    if (update["role"] == "user" && update["status"] == "saved")
      inputs.append(i);
  }
  return inputs;
}

qsizetype answerFor(const QJsonArray &messages, qsizetype index) {
  // Presentation moves updates before the reply. Neither rendered
  // positions nor repeated text identify which input to change.
  const auto entry = messages.at(index).toObject();
  if (entry["inputKind"] == "steer") {
    while (index > 0 && messages.at(index).toObject()["inputKind"] == "steer")
      --index;
    return index;
  }
  return entry["role"] == "user" ? index + 1 : index;
}

// Editing a question drops all its updates. Editing an accepted update
// keeps the question and earlier inputs. A retry keeps every saved input.
// Capture fresh IDs, never old run IDs, receipts or the editor's draft.
QList<ConversationInput> recaptureTurn(const Project &project,
                                       const QJsonArray &rows, qsizetype reply,
                                       qsizetype target,
                                       const std::optional<QString> &edit,
                                       QString &error) {
  QList<ConversationInput> inputs;
  for (const auto index : turnInputs(rows, reply)) {
    if (edit && index > target)
      break;
    auto source = rows.at(index).toObject();
    if (!source.contains("context"))
      source["context"] = QJsonArray{};
    const auto original = ConversationInput::fromJson(source, error);
    if (!original)
      return {};
    // The normal send path validates the question. Corrections follow
    // the same object and reference rules as live steering.
    if (!inputs.isEmpty() &&
        (!editableMessage(source) || original->TextRecovery ||
         original->ObjectId != inputs.front().ObjectId ||
         !images::references(original->Context).isEmpty() ||
         !EvidenceStore::validateBindings(project, original->Context, error)))
      return {};
    auto input = ConversationInput::capture(
        edit && index == target ? *edit : original->Text, original->ObjectId,
        original->Context, true);
    input.TextRecovery = original->TextRecovery;
    inputs.append(std::move(input));
  }
  return inputs;
}

// Only retained turns participate in future requests. Never reconstruct a
// compacted turn from the transcript or change a run's original audit files.
bool reviseTurn(QJsonObject &context, const QJsonArray &messages,
                qsizetype index, const QJsonObject &change) {
  const bool user = change["role"] == "user";
  const auto replyIndex = answerFor(messages, index);
  if (replyIndex <= 0 || replyIndex >= messages.size())
    return false;
  const auto question = messages[replyIndex - 1].toObject();
  const auto reply = messages[replyIndex].toObject();
  const auto run = reply["runId"].toString();
  if (run.isEmpty() || question["role"] != "user" ||
      reply["role"] != "assistant")
    return false;
  auto inputs = turnInputs(messages, replyIndex);
  auto groups = context["groups"].toArray();
  // Older contexts have no turn IDs. Align from the retained tail and
  // require both original texts; never replace by a text search alone.
  auto legacy = groups.size();
  for (auto i = messages.size(); i > replyIndex; --i) {
    const auto entry = messages[i - 1].toObject();
    if (entry["role"] == "assistant" && !entry["runId"].toString().isEmpty())
      --legacy;
  }
  for (qsizetype i = 0; i < groups.size(); ++i) {
    auto group = groups[i].toObject();
    const bool requestOnly = group.value("requestOnly").toBool();
    if (requestOnly && !user)
      continue;
    if (group.contains("messageId")) {
      // Restoring a reply version uses publicHistory: each earlier user
      // input has its own request-only group, and only the last one is
      // paired with the answer. Do not merge them or repeat an attachment.
      const auto target = user ? index : inputs.last();
      const auto key = target == inputs.last() ? reply["id"] : change["id"];
      if (group["messageId"] != key)
        continue;
      inputs = {target};
    } else if (group.contains("runId")) {
      if (group["runId"] != run)
        continue;
    } else if (requestOnly || inputs.size() != 1 || i != legacy ||
               group["prompt"] != messagePrompt(question) ||
               group["answer"] != reply["text"]) {
      continue;
    }

    // Use the same order and retention anchor as live steering. Retire
    // old tool/reasoning items without dropping the other public inputs.
    QStringList prompts;
    QJsonArray items;
    for (const auto row : std::as_const(inputs)) {
      const auto input = row == index ? change : messages.at(row).toObject();
      const auto text = !user && inputs.size() == 1 ? group["prompt"].toString()
                                                    : messagePrompt(input);
      prompts.append(text);
      if (!requestOnly) {
        auto item = ProviderCodec::message("user", text);
        const auto photos = images::references(input["context"].toArray());
        if (!photos.isEmpty())
          item["ndImages"] = photos;
        items.append(item);
      }
    }
    const auto prompt = prompts.join(HarnessLoop::FollowUpSeparator);
    const auto answer =
        user ? reply["text"].toString() : change["text"].toString();
    if (user)
      group.remove("protectedRange");
    group["prompt"] = prompt;
    if (!group.contains("messageId"))
      group["runId"] = run;
    if (requestOnly) {
      group["edited"] = true;
      group.remove("excerpt");
      items.append(ProviderCodec::message(
          "user", HarnessLoop::historicalRequest(prompt, true)));
    } else {
      group["answer"] = answer;
      items.append(ProviderCodec::message("assistant", answer));
    }
    group.remove("requiresTextOnly");
    group.remove("pendingReport");
    group.remove("pendingEffect");
    if (i + 1 == groups.size()) {
      context.remove("activePlan");
      context.remove("importFacts");
      context.remove("investigationNotes");
    }
    group["items"] = items;
    groups[i] = group;
    context["groups"] = groups;
    context.remove("chatInputHash");
    context.remove("committedChat");
    if (context.contains("usage")) {
      auto usage = context["usage"].toObject();
      usage["measured"] = false;
      usage["estimated"] = true;
      usage.remove("omittedReasoning");
      usage.remove("prefixInput");
      usage.remove("prefixDigest");
      usage.remove("checkpointBackoff");
      // A request-only group retains the run ID of a summarized source.
      // A plain checkpoint is one generated unit, without per-claim
      // provenance. Retire that projection rather than splicing user edits
      // into generated prose or restoring the omitted answer. Keep the
      // verbatim requests, native suffix, branch boundary and audit intact.
      if (requestOnly && context.value("plainCheckpoint").toBool()) {
        context["checkpoint"] = "";
        context.remove("plainCheckpoint");
        usage.remove("checkpointPreview");
        usage.remove("summaryThroughId");
      }
      context["usage"] = usage;
    }
    return true;
  }
  return false;
}

bool saveMessageEdit(const Project &project, const QString &session,
                     QJsonObject &conversation, const QString &id,
                     const QString &text, QJsonObject &revisedUsage,
                     QString &error) {
  if (text.trimmed().isEmpty())
    return false;
  auto messages = conversation["messages"].toArray();
  for (qsizetype i = 0; i < messages.size(); ++i) {
    auto entry = messages[i].toObject();
    if (entry["id"] != id)
      continue;
    if (!editableMessage(entry))
      return false;
    if (entry["text"] == text)
      return true;
    entry["text"] = text;
    entry["edited"] = true;

    const auto path = QDir(ProjectStore::sessionDirectory(project, session))
                          .filePath("router/context.json");
    QJsonObject previous;
    if (!ProjectStore::readJson(path, previous, error, true))
      return false;
    auto context = previous;
    const bool revised = reviseTurn(context, messages, i, entry);
    if (revised && previous.value("plainCheckpoint").toBool() &&
        !context.contains("plainCheckpoint"))
      entry["summaryRetired"] = true;
    if (revised && !ProjectStore::writeJson(path, context, error))
      return false;
    messages[i] = entry;
    auto saved = conversation;
    saved["messages"] = messages;
    if (!ProjectStore::saveConversation(project, saved, error, session)) {
      QString rollback;
      if (revised && !ProjectStore::writeJson(path, previous, rollback))
        error += "\n" + rollback;
      return false;
    }
    conversation = saved;
    if (revised)
      revisedUsage = context.value("usage").toObject();
    return true;
  }
  return false;
}

QVariantList requestTimeline(const QJsonObject &usage) {
  const auto answers = usage["contextAttempts"].toArray();
  const auto checkpoints = usage["summaryAttempts"].toArray();
  QVariantList result;
  qsizetype next = 0;
  for (qsizetype i = 0; i <= answers.size(); ++i) {
    while (next < checkpoints.size() &&
           checkpoints.at(next).toObject()["before"].toInteger(-1) == i)
      result.append(checkpoints.at(next++).toVariant());
    if (i < answers.size())
      result.append(answers.at(i).toVariant());
  }
  return result;
}
} // namespace

QVariantMap HarnessController::previewNextContext(bool side) {
  const auto *project = findProject(ActiveId);
  const auto *chat = side ? sideChat() : nullptr;
  if (!project || (side && !chat) || (chat ? chat->running() : running()))
    return {};
  const auto session = chat ? chat->id() : activeSession().Id;
  const auto path = QDir(ProjectStore::sessionDirectory(*project, session))
                        .filePath("router/context.json");
  QJsonObject context;
  QString error;
  QByteArray revision;
  if (!ProjectStore::readJson(path, context, error, true, &revision)) {
    emit operationError(error);
    return {};
  }
  // Join on saved identities, never by searching for repeated text. Only
  // return transcript excerpts, not provider items or attachment contents.
  enum class Kept { Pair, Request, Excerpt };
  QHash<QString, Kept> retained;
  QHash<QString, QString> originals, protectedSources;
  bool unlinked = false;
  const auto groups = context["groups"].toArray();
  qsizetype requests = 0;
  for (const auto &value : groups) {
    const auto group = value.toObject();
    const auto id = group["runId"].toString(group["messageId"].toString());
    const bool requestOnly = group["requestOnly"].toBool();
    if (requestOnly)
      ++requests;
    if (group.contains("protectedRange"))
      protectedSources.insert(id, HarnessLoop::protectedText(group));
    if (!id.isEmpty() && group["plainChat"].toBool() &&
        !group["excerpt"].toBool())
      originals.insert(id, group["prompt"].toString());
    if (!id.isEmpty())
      retained.insert(id, !requestOnly                ? Kept::Pair
                          : group["excerpt"].toBool() ? Kept::Excerpt
                                                      : Kept::Request);
    else
      unlinked = true;
  }
  const auto through =
      context["usage"].toObject()["summaryThroughId"].toString();
  const auto messages =
      chat ? chat->transcript() : activeConversation()["messages"].toArray();
  // An end marker describes a range, not proof that any specific fact
  // survived summarization. Do not infer replacements from similar prose.
  const bool summary = !context["checkpoint"].toString().isEmpty();
  qsizetype boundary = 0;
  if (summary && !through.isEmpty()) {
    for (qsizetype i = 0; i < messages.size(); ++i) {
      const auto entry = messages[i].toObject();
      if (entry["id"] == through ||
          (entry["role"] == "assistant" && entry["runId"] == through)) {
        boundary = i + 1;
        break;
      }
    }
  }
  QVariantList entries, sources, ranges, recoveries, attempts;
  qsizetype lastAnswer = 0;
  qsizetype verified = 0, needsOriginal = 0, protectedCount = 0;
  qsizetype lastKept = 0;
  QString lastKind;
  QString branch, latest, reason;
  QString turnKey;
  qsizetype pairedInput = -1;
  bool retry = false;
  for (qsizetype i = 0; i < messages.size(); ++i) {
    const auto entry = messages[i].toObject();
    const auto id = entry["id"].toString();
    const bool user = entry["role"] == "user";
    const auto status = entry["status"].toString();
    if (!user && entry["role"] != "assistant")
      continue;
    const auto run = user ? QString{} : entry["runId"].toString();
    if (!user && (status == "failed" || status == "interrupted" ||
                  status == "cancelled" || status == "partial")) {
      reason = entry["turnUsage"].toObject()["stopReason"].toString();
      if (reason != "stream" && reason != "timeout" && reason != "no_answer" &&
          reason != "context_limit" && reason != "output_limit")
        reason = status;
      retry = status != "cancelled";
    } else if (status == "succeeded")
      retry = false;

    // Match the same identities as reviseTurn, including after a version
    // switch. A retained run covers all saved inputs. A restored reply
    // covers only its final input; earlier inputs keep their own IDs.
    auto key = id;
    if (!user) {
      if (retained.contains(run))
        key = run;
    } else {
      if (entry["inputKind"] != "steer") {
        turnKey.clear();
        const auto next = i + 1 < messages.size()
                              ? messages.at(i + 1).toObject()
                              : QJsonObject{};
        if (next["role"] == "assistant") {
          turnKey = next["runId"].toString();
          pairedInput = -1;
          if (!retained.contains(turnKey) &&
              retained.contains(next["id"].toString())) {
            turnKey = next["id"].toString();
            pairedInput = turnInputs(messages, i + 1).last();
          }
        }
      }
      if (status == "saved" && !turnKey.isEmpty() && !retained.contains(id) &&
          (pairedInput < 0 || pairedInput == i))
        key = turnKey;
    }
    const bool selectable =
        user ? status == "saved" : status == "succeeded" || status == "partial";
    if (selectable)
      latest = id;
    const auto kept = retained.constFind(key);
    const bool active =
        kept != retained.cend() && (user || *kept == Kept::Pair);
    const bool edited = entry["edited"].toBool();
    const auto excerpt = entry["text"].toString().left(160);
    // Only display recorded outcomes. An edit inside a summary's range
    // alone is not proof that it contradicts a fact in the summary.
    QVariantMap detail;
    QVariantList timeline;
    QString delivery;
    if (entry["summaryRetired"].toBool())
      detail["summaryRetired"] = true;
    if (!user && !entry["inherited"].toBool()) {
      const auto usage = entry["turnUsage"].toObject();
      timeline = requestTimeline(usage);
      // A receipt belongs to that exact request and answer. In particular,
      // a saved edit is not what the provider or output validator saw.
      const auto question = i ? messages.at(i - 1).toObject() : QJsonObject{};
      const bool original =
          !edited && question["role"] == "user" && !question["edited"].toBool();
      if (status != "succeeded")
        delivery = "incomplete";
      else if (original && usage["delivery"] == "verified")
        delivery = "verified";
      else
        delivery = "unverified";
      if (!usage["contextAttempts"].toArray().isEmpty()) {
        attempts = usage["contextAttempts"].toArray().toVariantList();
        lastAnswer = i + 1;
      }
      const auto state = entry["retryState"].toString();
      const bool interrupted = state == "paused" || state == "unknown";
      const auto data =
          interrupted ? entry : usage["recoveryDetail"].toObject();
      if (interrupted)
        detail["retryState"] = state;
      for (const auto *key :
           {"answerRetriesLeft", "summaryRetriesLeft", "continuationsLeft",
            "summaryCorrections", "serverWaitMs", "copySpaces"})
        if (data[key].toInt(-1) >= 0)
          detail[key] = data[key].toInt();
      for (const auto *key : {"keptHistory", "previewMismatch"})
        if (data[key].toBool())
          detail[key] = true;
      const auto waited = usage["phases"].toObject()["retryWaitMs"].toInteger();
      if (waited > 0)
        detail["retryWaitMs"] = waited;
    }
    if (!detail.isEmpty()) {
      detail["number"] = i + 1;
      recoveries.append(detail);
    }
    if (!id.isEmpty() && (!excerpt.isEmpty() || !timeline.isEmpty())) {
      QString kind = "record";
      if (active)
        kind = *kept == Kept::Pair      ? "full"
               : *kept == Kept::Request ? "request"
                                        : "excerpt";
      else if (kept == retained.cend() && unlinked)
        kind = "unknown";
      else if (!edited && selectable && summary)
        kind = !boundary ? "unknown" : i < boundary ? "range" : "record";
      if (active) {
        if (lastKept == i && lastKind == kind) {
          auto range = ranges.last().toMap();
          range["last"] = i + 1;
          ranges.last() = range;
        } else {
          ranges.append(
              QVariantMap{{"first", i + 1}, {"last", i + 1}, {"kind", kind}});
        }
        lastKind = kind;
        lastKept = i + 1;
      }
      QVariantMap source{{"id", id},
                         {"number", i + 1},
                         {"kind", kind},
                         {"role", entry["role"].toString()},
                         {"branchable", selectable},
                         {"edited", edited},
                         {"excerpt", excerpt}};
      // A source can be pinned only if it still matches the entire public
      // user message. Never expose hidden context, or revive retired text.
      if (user && selectable && !key.isEmpty() &&
          originals.value(key) == entry["text"].toString())
        source["pinKey"] = key;
      const auto keptText = protectedSources.value(key);
      if (user && selectable && !keptText.isEmpty() &&
          entry["text"].toString().contains(keptText)) {
        source["protectedText"] = keptText;
        source["protectedKey"] = key;
        ++protectedCount;
      }
      if (selectable && (!active || kind == "excerpt"))
        ++needsOriginal;
      if (!delivery.isEmpty()) {
        source["delivery"] = delivery;
        if (delivery == "verified")
          ++verified;
      }
      if (!timeline.isEmpty())
        source["timeline"] = timeline;
      sources.append(source);
    }
    if (!edited && !(user && active))
      continue;
    entries.append(QVariantMap{{"number", i + 1},
                               {"kind", !active  ? "record"
                                        : edited ? "edit"
                                                 : "request"},
                               {"excerpt", excerpt}});
    if (!active && selectable)
      branch = id;
  }
  // A draft is not a POST. Estimate its incremental public text only,
  // without selecting tools, running Auto or sending a preview request.
  const auto profile = chatModel(side);
  QVariantMap projection;
  const auto usage = context["usage"].toObject();
  const auto saved = usage["tokens"].toInteger(-1);
  if (saved >= 0 && saved <= profile.ContextTokens &&
      context["profile"] == profile.identity()) {
    const auto text = chat ? chat->draft() : draft();
    const auto delta =
        text.isEmpty()
            ? 0
            : ContextUsage::estimate(
                  {{"input",
                    QJsonArray{ProviderCodec::message("user", text)}}}) -
                  model_limits::kContextEnvelopeTokens;
    const auto next = saved + usage["projectionSaving"].toInt() + delta;
    projection["tokens"] = next;
    projection["mayCompact"] = next >= profile.compactionThreshold();
  }
  const auto *runtime = chatRuntime(side);
  QStringList pending;
  for (const auto &item : chat ? chat->pendingInputs() : pendingInputs())
    pending.append(item.toMap().value("text").toString().left(160));
  const QVariantMap resume{
      {"pending", pending},
      {"paused", chat ? chat->queuePaused() : queuePaused()},
      {"draft", !(chat ? chat->draft() : draft()).isEmpty()},
      {"review", runtime && (runtime->reviewPending() ||
                             runtime->awaitingConfirmation())},
      {"verified", verified},
      {"protectedCount", protectedCount},
      {"needsOriginal", needsOriginal}};
  return {{"entries", entries},
          {"resume", resume},
          {"projection", projection},
          {"lastAnswer", lastAnswer},
          {"contextAttempts", attempts},
          {"session", session},
          {"revision", QString::fromLatin1(revision.toHex())},
          {"focusLimit", model_limits::kCompactFocusCharacters},
          {"bytesPerToken", model_limits::kEstimatedBytesPerToken},
          {"sources", sources},
          {"origin", (chat ? chat->branchOrigin()
                           : activeConversation()["branchOrigin"].toObject())
                         .toVariantMap()},
          {"retainedRanges", ranges},
          {"recoveries", recoveries},
          {"turns", groups.size() - requests},
          {"requests", requests},
          {"summary", summary},
          {"through", boundary},
          {"stopReason", reason},
          {"manualRetry", retry},
          {"branchId", branch.isEmpty() ? latest : branch}};
}

bool HarnessController::setContextProtection(bool side,
                                             const QVariantMap &selection) {
  const auto *project = findProject(ActiveId);
  auto *runtime = chatRuntime(side);
  if (!project || reviewBusy() ||
      (runtime &&
       (runtime->reviewPending() || runtime->awaitingConfirmation())))
    return false;
  const auto snapshot = previewNextContext(side);
  const auto session = snapshot.value("session").toString();
  const auto text = selection.value("text").toString();
  if (snapshot.value("revision").toString().isEmpty() ||
      selection.value("session") != snapshot.value("session") ||
      selection.value("revision") != snapshot.value("revision") ||
      selection.value("text").typeId() != QMetaType::QString ||
      (!text.isEmpty() && (text.trimmed().isEmpty() || !text.isValidUtf16())))
    return false;

  // Only the public user source may grant protection. After an excerpt
  // replaces it, permit removal but never restore omitted text.
  QString key;
  for (const auto &item : snapshot.value("sources").toList()) {
    const auto source = item.toMap();
    if (source.value("id") != selection.value("id"))
      continue;
    if (!text.isEmpty() && source.contains("protectedKey"))
      return false;
    key = source.value(text.isEmpty() ? "protectedKey" : "pinKey").toString();
    break;
  }
  if (key.isEmpty())
    return false;
  const auto path = QDir(ProjectStore::sessionDirectory(*project, session))
                        .filePath("router/context.json");
  QString error;
  QJsonObject context;
  QByteArray revision;
  if (!ProjectStore::readJson(path, context, error, false, &revision)) {
    emit operationError(error);
    return false;
  }
  if (QString::fromLatin1(revision.toHex()) !=
      snapshot.value("revision").toString())
    return false;
  auto groups = context["groups"].toArray();
  bool found = false;
  for (qsizetype i = 0; i < groups.size(); ++i) {
    auto group = groups.at(i).toObject();
    if (group.value("runId").toString(group.value("messageId").toString()) !=
        key)
      continue;
    if (found)
      return false;
    found = true;
    if (text.isEmpty())
      group.remove("protectedRange");
    else {
      const auto start = group["prompt"].toString().indexOf(text);
      if (start < 0)
        return false;
      group["protectedRange"] = QJsonArray{start, text.size()};
    }
    groups[i] = group;
  }
  if (!found)
    return false;
  context["groups"] = groups;
  if (!ProjectStore::writeJson(path, context, error)) {
    emit operationError(error);
    return false;
  }
  if (runtime)
    runtime->discardCompaction();
  emit workspaceChanged();
  return true;
}

bool HarnessController::compactSelected(bool side,
                                        const QVariantMap &selection) {
  const auto snapshot = previewNextContext(side);
  const auto focus = selection.value("focus").toString().trimmed();
  const auto pins = selection.value("pins").toMap();
  auto *runtime = chatRuntime(side);
  const bool deferred = runtime && runtime->awaitingConfirmation();
  const auto confirm = selection.value("confirm").toString();
  const auto invalid = [this] {
    emit operationError(
        tr("Check the selection and reopen the compaction preview."));
    return false;
  };
  if (snapshot.value("revision").toString().isEmpty() ||
      selection.value("revision") != snapshot.value("revision") ||
      selection.value("session") != snapshot.value("session") ||
      (deferred ? confirm != runtime->runId() : !confirm.isEmpty()) ||
      focus.size() > model_limits::kCompactFocusCharacters ||
      (pins.isEmpty() && focus.isEmpty()) ||
      (selection.contains("pins") &&
       selection.value("pins").typeId() != QMetaType::QVariantMap))
    return invalid();

  const auto messages = side ? sideChat()->transcript()
                             : activeConversation()["messages"].toArray();
  QJsonObject selected;
  for (const auto &entry : snapshot.value("sources").toList()) {
    const auto row = entry.toMap();
    const auto key = row.value("pinKey").toString();
    if (key.isEmpty() || !pins.contains(key))
      continue;
    const auto text = pins.value(key).toString();
    const auto original = messages.at(row.value("number").toInt() - 1)
                              .toObject()["text"]
                              .toString();
    if (row.contains("protectedKey") || selected.contains(key) ||
        text.trimmed().isEmpty() || !text.isValidUtf16() ||
        !original.contains(text))
      return invalid();
    selected[key] = text;
  }
  if (selected.size() != pins.size())
    return invalid();
  if (deferred)
    runtime->discardCompaction();
  return startCompaction(side,
                         {{"revision", snapshot.value("revision").toString()},
                          {"pins", selected},
                          {"focus", focus}});
}

QVariantMap HarnessController::usageReport(bool side,
                                           const QVariantMap &tariff) {
  const auto *project = findProject(ActiveId);
  const auto *chat = side ? sideChat() : nullptr;
  if (!project || (side && !chat))
    return {};
  const auto id = chat ? chat->id() : activeSession().Id;
  return SessionUsage::report(ProjectStore::sessionDirectory(*project, id),
                              chatModel(side), tariff);
}

void ReplyRevision::appendUpdates(QJsonArray &messages) const {
  for (const auto &input : Updates) {
    auto message = input.message();
    message["inputKind"] = "steer";
    messages.append(message);
  }
}

void ReplyRevision::configure(ResearchRunOptions &options) const {
  // A later answer may already have made it into project memory. Rebuild
  // from this continuation alone without changing the user's preferences.
  options.UseMemory = false;
  for (const auto &input : Updates)
    options.InitialUpdates.append(input.prompt());
  if (!Updates.isEmpty())
    options.UserPrompt = Updates.last().Text;
}

bool HarnessController::regenerateAnswer(const QString &answerId, bool side) {
  return changeReply(answerId, side, std::nullopt, std::nullopt);
}
bool HarnessController::editAndResend(const QString &questionId,
                                      const QString &text, bool side) {
  return !text.trimmed().isEmpty() &&
         changeReply(questionId, side, text, std::nullopt);
}
bool HarnessController::selectReplyVersion(const QString &answerId, int index,
                                           bool side) {
  return changeReply(answerId, side, std::nullopt, index);
}

bool HarnessController::changeReply(const QString &id, bool side,
                                    const std::optional<QString> &edit,
                                    const std::optional<int> &selection) {
  const auto session = activeSession();
  const auto *project = findProject(ActiveId);
  auto *chat = side ? sideChat() : nullptr;
  if (id.isEmpty() || !project || (side && !chat) ||
      WritingProjects.contains(ActiveId) ||
      !SessionIndexes.value(ActiveId).visible(session.Id) || reviewBusy() ||
      sessionBusy(session, true))
    return false;
  // A workbench preview may browse local versions. Sending additionally
  // requires a prepared binding and the saved question's original object.
  if (WorkbenchClient &&
      (side || (!selection && (!edit || WorkbenchAttachment.isEmpty()))))
    return false;
  ReplyRevision replacement;
  auto &revision = replacement.Conversation;
  revision = side ? chat->revisionSource() : activeConversation();
  const auto rows = revision.value("messages").toArray();
  qsizetype target = -1;
  for (qsizetype i = 0; i < rows.size(); ++i) {
    const auto row = rows.at(i).toObject();
    const auto status = row.value("status");
    if (status == "save_pending" || status == "pending" || status == "running")
      return false;
    if (row["id"] == id) {
      if (target >= 0 || !editableMessage(row) ||
          row["role"] != (edit ? "user" : "assistant"))
        return false;
      target = i;
    }
  }
  if (target < 0)
    return false;
  const auto start = answerFor(rows, target) - 1;
  if (start < 0 || start + 1 >= rows.size())
    return false;
  const auto question = rows.at(start).toObject();
  if (!isReplyPair(question, rows.at(start + 1).toObject()))
    return false;

  // One slot is live in messages. Save only the replaced suffix, including
  // its follow-ups. Nested version sets follow their question IDs, so they
  // survive changing a much earlier reply without copying the shared prefix.
  auto groups = revision.value("replyVersions").toObject();
  const auto questionId = question["id"].toString();
  auto group = groups.take(questionId).toObject();
  auto versions = group["versions"].toArray();
  const int current = group["current"].toInt();
  if (versions.isEmpty())
    versions.append(QJsonArray{});
  if (selection && (*selection < 0 || *selection >= versions.size() ||
                    *selection == current))
    return false;
  QJsonArray before, previous;
  for (qsizetype i = 0; i < rows.size(); ++i)
    (i < start ? before : previous).append(rows.at(i));
  versions[current] = previous;
  QString nextId;
  QString error;
  std::optional<ConversationInput> input;
  if (selection) {
    const auto next = versions.at(*selection).toArray();
    nextId = next.first().toObject()["id"].toString();
    for (const auto &row : next)
      before.append(row);
    versions[*selection] = QJsonArray{};
    group["current"] = *selection;
  } else {
    auto inputs = recaptureTurn(*project, rows, start + 1, target, edit, error);
    if (inputs.isEmpty()) {
      if (!error.isEmpty())
        emit operationError(error);
      return false;
    }
    input = inputs.takeFirst();
    if (WorkbenchClient && (project->Objects.isEmpty() ||
                            project->Objects.front().Id != input->ObjectId))
      return false;
    replacement.Updates = std::move(inputs);
    nextId = input->Id;
    group["current"] = versions.size();
    versions.append(QJsonArray{});
    // Only stage this item in the local copy. The composer, recovery flag,
    // attachments and saved draft stay put. Persist once the pair exists.
    revision["pendingInputs"] = QJsonArray{input->toJson()};
    revision["queuePaused"] = false;
  }
  group["versions"] = versions;
  groups[nextId] = group;
  revision["replyVersions"] = groups;
  revision["messages"] = before;
  revision.remove("chatReceipt");

  if (input) {
    const auto started =
        side ? startSideRequest("queue", &replacement)
             : beginRequest(session, input->prompt(), input->ObjectId, false,
                            input->toJson(), &replacement);
    // A local start failure after publication is a real, switchable
    // failed answer. A preflight rejection never touched the transcript.
    return started || (side ? chat->revisionSource() : activeConversation())
                          .value("replyVersions")
                          .toObject()
                          .contains(nextId);
  }
  if (!chat)
    return commitConversation(session, revision, true);
  if (chat->commitRevision(chatModel(true), revision, error))
    return true;
  emit operationError(error);
  return false;
}

bool HarnessController::editMessage(const QString &id, const QString &text,
                                    bool side) {
  if (side) {
    auto *chat = sideChat();
    return chat && chat->editMessage(id, text);
  }
  const auto session = activeSession();
  const auto *project = findProject(ActiveId);
  auto *runtime = Runtimes.value(session);
  if (!project || reviewBusy() || running() ||
      (runtime && runtime->reviewPending()))
    return false;
  QString error;
  auto value = activeConversation();
  QJsonObject usage;
  if (!saveMessageEdit(*project, session.Id, value, id, text, usage, error)) {
    if (!error.isEmpty())
      emit operationError(error);
    return false;
  }
  Conversations[session] = value;
  if (runtime)
    runtime->messageEdited(usage);
  emit messagesChanged();
  emit workspaceChanged();
  return true;
}

bool SideChat::editMessage(const QString &id, const QString &text) {
  if (running() || reviewPending())
    return false;
  QString error;
  QJsonObject usage;
  if (!saveMessageEdit(ProjectValue, Id, Conversation, id, text, usage,
                       error)) {
    if (!error.isEmpty())
      emit operationError(error);
    return false;
  }
  Runtime.messageEdited(usage);
  const auto title = conversationTitle(Conversation);
  if (Title != title) {
    Title = title;
    emit titleChanged();
  }
  emit messagesChanged();
  return true;
}

bool HarnessController::commitConversation(const SessionKey &session,
                                           const QJsonObject &value,
                                           bool revised) {
  QString error;
  const auto *project = findProject(session.ProjectId);
  if (!project)
    return false;
  auto *runtime = Runtimes.value(session);
  QJsonObject usage;
  QString message;
  const bool saved =
      revised ? saveReplyRevision(*project, session.Id, effectiveModel(session),
                                  value, usage, message, error)
              : ProjectStore::saveConversation(
                    *project, ResearchRuntime::autosave(value, runtime), error,
                    session.Id);
  if (!saved) {
    emit operationError(error);
    return false;
  }
  const bool firstMessage =
      Conversations.value(session)["messages"].toArray().isEmpty() &&
      !value["messages"].toArray().isEmpty();
  Conversations[session] = value;
  if (revised && runtime)
    runtime->messageEdited(usage);
  if (!message.isEmpty())
    emit notice(message);
  if (firstMessage || revised)
    emit workspaceChanged();
  if (session == activeSession()) {
    DraftTimer.stop();
    DraftDirty = false;
    emit conversationChanged();
    emit messagesChanged();
  }
  return true;
}
bool HarnessController::submitRequest(const QString &objectId,
                                      const QString &mode, bool verbatim) {
  const auto *project = findProject(ActiveId);
  if (!project ||
      (draft().trimmed().isEmpty() &&
       images::references(activeConversation()["context"].toArray())
           .isEmpty()) ||
      (!objectId.isEmpty() && !findObject(*project, objectId)))
    return false;
  return submitCapturedInput(
      ConversationInput::capture(draft(), objectId,
                                 activeConversation()["context"].toArray(),
                                 verbatim),
      mode);
}

bool HarnessController::submitCapturedInput(const ConversationInput &input,
                                            const QString &mode) {
  if (!images::references(input.Context).isEmpty()) {
    const auto *project = findProject(ActiveId);
    QString error;
    if (!project || !images::ready(*project, effectiveModel(activeSession()),
                                   input.Context, error)) {
      emit operationError(error);
      return false;
    }
    if (mode == "steer" && running()) {
      emit operationError(tr("Queue images for the next turn."));
      return false;
    }
  }
  if (mode != "queue" && mode != "steer") {
    emit operationError(tr("Unknown message send mode."));
    return false;
  }
  const auto &objectId = input.ObjectId;
  auto value = activeConversation();
  value["draft"] = "";
  value["context"] = QJsonArray{};
  // A restored recovery draft must not inherit a running turn's tools.
  // Queue it as its own text-only turn instead.
  if (mode == "steer" && running() && !value.value("recoveryDraft").toBool()) {
    if (!Runtimes[activeSession()]->canSteer())
      return false;
    if (Runtimes[activeSession()]->selectedObjectId() != objectId) {
      emit operationError(tr("The running analysis keeps its object scope. "
                             "Queue messages for another object for the next "
                             "round."));
      return false;
    }
    const auto previous = activeConversation();
    input.appendSteer(value);
    if (!commitConversation(activeSession(), value))
      return false;
    QString error;
    if (!Runtimes[activeSession()]->steer(input.Id, input.prompt(), error,
                                          input.Text)) {
      commitConversation(activeSession(), previous);
      emit operationError(error);
      return false;
    }
    return true;
  }
  input.enqueue(value);
  if (!commitConversation(activeSession(), value))
    return false;
  // Explicit queued work takes precedence over an automatically scheduled goal
  // round, without cancelling the round already in progress.
  pauseSessionGoal(activeSession());
  if (running())
    Runtimes[activeSession()]->discardCompaction();
  return running() || value["queuePaused"].toBool() ||
         dispatchQueuedInput(activeSession());
}
bool HarnessController::dispatchQueuedInput(const SessionKey &session) {
  const auto *runtime = Runtimes.value(session);
  const auto value = Conversations.value(session);
  if (!SessionIndexes.value(session.ProjectId).visible(session.Id) ||
      WritingProjects.contains(session.ProjectId) ||
      (runtime && (runtime->running() || runtime->reviewPending())) ||
      value["queuePaused"].toBool())
    return false;
  const auto pending = value["pendingInputs"].toArray();
  if (pending.isEmpty())
    return false;
  QString error;
  const auto input =
      ConversationInput::fromJson(pending.first().toObject(), error);
  if (!input) {
    emit operationError(error);
    return false;
  }
  if (!beginRequest(session, input->prompt(), input->ObjectId, false,
                    input->toJson())) {
    setQueuePaused(session, true);
    return false;
  }
  return true;
}
bool HarnessController::setQueuePaused(const SessionKey &session, bool paused) {
  auto value = Conversations.value(session);
  value["queuePaused"] = paused;
  return commitConversation(session, value);
}
bool HarnessController::steerDraft(const QString &objectId,
                                   const QString &runId, bool side) {
  // A regular Send crossing a turn boundary remains a new request. Never
  // redirect a different task just because it has already started.
  const auto *runtime = chatRuntime(side);
  const bool steer = runtime && runtime->runId() == runId &&
                     runtime->canSteer() &&
                     runtime->selectedObjectId() == objectId;
  const auto mode = steer ? "steer" : "queue";
  return side ? submitSideRequest(mode) : submitRequest(objectId, mode);
}
bool HarnessController::steerQueuedInput(const QString &id,
                                         const QString &runId, bool side) {
  const auto *project = findProject(ActiveId);
  auto *runtime = chatRuntime(side);
  // The displayed turn can finish and start the next queued request while
  // the click is in transit. Never redirect that new turn.
  if (!project || reviewBusy() || !runtime || !runtime->canSteer() ||
      runtime->runId() != runId)
    return false;
  const auto session = activeSession();
  QString error;
  const bool accepted =
      side ? sideChat()->steerQueuedInput(*project, id, error)
           : steerQueued(*project, *runtime, activeConversation(), id, error,
                         [&](const QJsonObject &updated) {
                           return commitConversation(session, updated);
                         });
  if (!error.isEmpty())
    emit operationError(error);
  return accepted;
}

bool SideChat::steerQueuedInput(const Project &project, const QString &id,
                                QString &error) {
  return steerQueued(project, Runtime, Conversation, id, error,
                     [&](const QJsonObject &updated) {
                       if (!commitDraft(updated, error))
                         return false;
                       emit messagesChanged();
                       return true;
                     });
}

bool HarnessController::updateQueuedInput(const QString &id,
                                          const QString &action,
                                          const QString &text, bool side) {
  if (side) {
    auto *chat = sideChat();
    return chat && chat->updateQueuedInput(id, action, text);
  }
  auto value = activeConversation();
  return reviseQueue(value, id, action, text) &&
         commitConversation(activeSession(), value);
}

bool SideChat::updateQueuedInput(const QString &id, const QString &action,
                                 const QString &text) {
  const auto previous = Conversation;
  if (!reviseQueue(Conversation, id, action, text))
    return false;
  Dirty = true;
  QString error;
  if (!flush(error)) {
    Conversation = previous;
    emit operationError(error);
    return false;
  }
  emit draftChanged();
  return true;
}
void HarnessController::discardQueuedInput(const QString &id) {
  auto value = activeConversation();
  auto pending = value["pendingInputs"].toArray();
  for (qsizetype i = 0; i < pending.size(); ++i)
    if (pending[i].toObject()["id"] == id) {
      const auto removed = pending.takeAt(i).toObject();
      value["pendingInputs"] = pending;
      if (commitConversation(activeSession(), value) &&
          !images::references(removed["context"].toArray()).isEmpty())
        if (const auto *project = findProject(ActiveId))
          images::collectUnused(*project);
      return;
    }
}
bool HarnessController::resumeInputQueue() {
  if (!findProject(ActiveId) ||
      activeConversation()["pendingInputs"].toArray().isEmpty() ||
      !setQueuePaused(activeSession(), false))
    return false;
  pauseSessionGoal(activeSession());
  return running() || dispatchQueuedInput(activeSession());
}
QVariantList HarnessController::execution(const QString &runId) {
  const auto *project = findProject(ActiveId);
  if (!project)
    return {};
  if (const auto *runtime = Runtimes.value(activeSession());
      runtime && runtime->runId() == runId)
    return runtime->execution();
  for (const auto &id : SideChatIds.value(activeSession())) {
    const auto *chat = SideChats.value(ActiveId + '/' + id);
    if (chat->runId() == runId)
      return chat->execution();
  }
  QString error;
  const auto result = ExecutionTrace::read(*project, runId, error);
  if (!error.isEmpty())
    emit operationError(error);
  return result;
}
} // namespace neverd::harness
