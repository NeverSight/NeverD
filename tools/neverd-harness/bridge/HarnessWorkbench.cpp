//===- HarnessWorkbench.cpp - Headless workbench conversation -----------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//

#include "HarnessWorkbench.h"

#include "Config.h"
#include "client/HarnessProtocol.h"
#include "project/ConversationInput.h"
#include "project/ImageStore.h"

#include <QCoreApplication>
#include <QJsonArray>
#include <QJsonDocument>
#include <QScopedValueRollback>
#include <algorithm>
#include <initializer_list>
#include <utility>

namespace neverd::harness {
namespace {
// HarnessWorkbench has no Q_OBJECT; its own tr() would use the QObject context.
struct Text {
  Q_DECLARE_TR_FUNCTIONS(neverd::harness::HarnessWorkbench)
};

constexpr qsizetype ExecutionRowsPerMessage = 64;

constexpr const char *FollowUpFields[] = {"followUpCount", "hasFollowUpDraft",
                                          "followUpTitle"};

// A draft badge on an earlier message must not invalidate an editor farther
// down the chat. Any actual content/version change still revokes the suffix.
bool sameEditContext(QJsonObject before, QJsonObject after) {
  if (before == after)
    return true;
  for (const auto *field : FollowUpFields) {
    before.remove(field);
    after.remove(field);
  }
  return before == after;
}

// Saved turns can also contain context previews, replay receipts and provider
// metadata. A timing disclosure needs counters, not that private envelope.
QJsonObject turnSummary(const QJsonObject &usage) {
  QJsonObject result;
  const auto numbers = [](const QJsonObject &source, QJsonObject &out,
                          std::initializer_list<const char *> fields) {
    for (const auto *name : fields)
      if (const auto value = source.value(name); value.isDouble())
        out.insert(name, value);
  };
  numbers(usage, result,
          {"elapsedMs", "input", "output", "cached", "reasoningTokens",
           "executionRows", "failedTools"});
  for (const auto *name :
       {"hasExecution", "estimated", "incomplete", "cacheIncomplete"})
    if (const auto value = usage.value(name); value.isBool())
      result.insert(name, value);
  const auto decision = [](const QJsonObject &source) {
    QJsonObject selected;
    if (source.value("level").isString())
      selected = {{"level", source.value("level").toString()},
                  {"reason", source.value("reason").toString()}};
    return selected;
  };
  const auto effort = usage.value("effort").toObject();
  auto selected = decision(effort);
  if (const auto first = decision(effort.value("first").toObject());
      !first.isEmpty())
    selected["first"] = first;
  if (!selected.isEmpty())
    result["effort"] = selected;
  const auto timing = usage.value("phases").toObject();
  QJsonObject phases;
  for (const auto *name :
       {"judge", "answer", "commentary", "summary", "retry"}) {
    const auto source = timing.value(name).toObject();
    QJsonObject phase;
    numbers(source, phase, {"requests", "input", "output", "ms"});
    for (const auto *flag : {"estimated", "incomplete"})
      if (source.value(flag).isBool())
        phase.insert(flag, source.value(flag));
    if (!phase.isEmpty())
      phases.insert(name, phase);
  }
  if (!phases.isEmpty())
    result["phases"] = phases;
  return result;
}

QJsonObject executionSummary(const QJsonObject &record) {
  QJsonObject summary;
  for (const auto *field :
       {"label", "name", "address", "state", "elapsedMs", "evidenceId"})
    summary.insert(field, record.value(field));
  if (record.value("kind") == "user_input_applied")
    summary["inputApplied"] = true;
  if (record.value("state") == "failed") {
    const auto error = record.value("result").toObject().value("error");
    summary.insert("error", error.isObject() ? error.toObject().value("message")
                                             : error);
  }
  return summary;
}

} // namespace

HarnessWorkbench::HarnessWorkbench(
    const QString &home, std::function<void(const QJsonObject &)> publish)
    : Controller(home, this), Publish(std::move(publish)) {
  connect(&Controller, &HarnessController::credentialChanged, this,
          [this] { finishPreparation(); });
  connect(&Controller, &HarnessController::modelListResolved, this,
          [this](int requestId, const QJsonArray &, const QString &error) {
            const auto models = error.isEmpty()
                                    ? Controller.workbenchModelChoices()
                                    : QJsonArray{};
            Publish({{"type", "chat_models"},
                     {"requestId", requestId},
                     {"models", models},
                     {"failed", models.isEmpty()}});
          });
  connect(&Controller, &HarnessController::operationError, this,
          [this](const QString &error) {
            if (ActionError)
              *ActionError = error;
            else
              fail(error);
          });
  connect(&Controller, &HarnessController::messagesChanged, this,
          [this] { publishMessages(); });
  connect(&Controller, &HarnessController::conversationChanged, this,
          [this] { publishQueue(); });
  connect(&Controller, &HarnessController::runChanged, this,
          [this] { publishState(); });
  connect(&Controller, &HarnessController::goalChanged, this,
          [this] { publishState(); });
  connect(&Controller, &HarnessController::passageUpdated, this,
          [this](const QVariantMap &thread) {
            Publish({{"type", "passage_updated"},
                     {"thread", QJsonObject::fromVariantMap(thread)}});
          });
  connect(&Controller, &HarnessController::advisorResolved, this,
          [this](const QString &request, const QString &answer,
                 const QString &error) {
            Publish({{"type", "advisor_resolved"},
                     {"requestId", request},
                     {"answer", answer},
                     {"text", error}});
          });
  connect(
      &Controller, &HarnessController::executionRow, this,
      [this](const QString &runId, qsizetype index, const QJsonObject &record) {
        if (Ready)
          publishExecution(runId, index, QJsonArray{executionSummary(record)});
      });
  connect(&Controller, &HarnessController::runFinished, this, [this] {
    publishMessages();
    publishState();
  });
}

void HarnessWorkbench::fail(const QString &text, bool fatal) {
  Publish({{"type", "error"},
           {"text", text},
           {"running", Controller.running()},
           {"fatal", fatal}});
}

void HarnessWorkbench::announceReady() {
  Ready = true;
  QJsonObject ready{
      {"type", "ready"},
      {"protocol", wire::kVersion},
      {"modelControls", true},
      {"chatModelList", true},
      {"chatControls", true},
      {"replyControls", true},
      {"imageInputs", true},
      {"historyControls", true},
      {"chatRowControls", true},
      {"archiveControls", true},
      {"queueControls", true},
      {"steeringControls", true},
      {"threadControls", true},
      {"goalControls", true},
      {"passageThreads", true},
      {"relatedChats", true},
      {"advisorControls", true},
      {"usageControls", true},
      {"evidencePreview", true},
      {"localPromptControls", true},
      {"localDraftControls", true},
      {"hasSavedDraft", !Controller.workbenchDraft(&*Preview).isEmpty()},
      {"session", Preview->Index.Active},
      {"multipleChats",
       Preview->Index.Ids.size() - Preview->Index.Archived.size() > 1},
      {"pinned", Preview->Index.Pinned.contains(Preview->Index.Active)},
      {"title", Preview->Title},
      {"number", Preview->Index.Ids.indexOf(Preview->Index.Active) + 1}};
  // A saved transcript opens without reading model configuration. Its
  // composer requests the choices when the user starts a new question.
  ready["sessionModelControls"] = true;
  if (Preview->Messages.isEmpty())
    Controller.addWorkbenchModels(ready, &*Preview);
  // A goal may be interrupted before its first message. Don't prepare a
  // worker or fail an otherwise readable history to display its status.
  QString error;
  const auto goal = Controller.workbenchGoal(&*Preview, error);
  if (!goal.value("id").toString().isEmpty()) {
    ready["goalStatus"] = goal["status"];
    ready["goalRounds"] = goal["rounds"];
    ready["goalLimit"] = goal["roundLimit"];
  }
  Publish(ready);
  publishMessages();
}

void HarnessWorkbench::finishPreparation() {
  if (!Prepared || AnalysisReady || Controller.credentialBusy())
    return;
  if (!Controller.credentialStatus().isEmpty()) {
    fail(Controller.credentialStatus(), true);
    return;
  }
  AnalysisReady = true;
  QJsonObject response;
  Controller.addWorkbenchModels(response, nullptr);
  response["type"] = "analysis_ready";
  Publish(response);
}

void HarnessWorkbench::prepare(const QString &attachment) {
  if (Prepared) {
    if (AnalysisReady)
      Publish({{"type", "analysis_ready"}});
    return;
  }
  QString error;
  if (!Controller.initializeWorkbench(*Preview, attachment, error)) {
    fail(error, true);
    return;
  }
  Prepared = true;
  Preview.reset();
  publishMessages();
  finishPreparation();
}

void HarnessWorkbench::publishMessages() {
  if (!Ready)
    return;
  const auto messages =
      Controller.activeId().isEmpty()
          ? Preview->Messages
          : QJsonArray::fromVariantList(Controller.messages());
  const auto tail = wire::changedTail(Published, messages);
  if (tail.isEmpty())
    return;
  // Never expose persistent message IDs. An edit handle refers to one
  // version of a displayed row, not to an arbitrary row in a project.
  const auto from = tail["from"].toInteger();
  auto rekey = from;
  while (rekey < messages.size() && rekey < Published.size() &&
         sameEditContext(Published.at(rekey).toObject(),
                         messages.at(rekey).toObject()))
    ++rekey;
  EditKeys.resize(rekey);
  // The store keeps the question/answer pair together for replay and
  // editing. Render its updates just before the answer, as in standalone.
  // If only an update changed, include the whole group in the wire delta.
  auto first = from;
  const auto isUpdate = [](const QJsonArray &rows, qsizetype i) {
    return i < rows.size() && rows.at(i).toObject()["inputKind"] == "steer";
  };
  while (first > 0 && (isUpdate(messages, first) || isUpdate(Published, first)))
    --first;
  ImageKeys.removeIf(
      [first](const auto &entry) { return entry.value().first >= first; });
  QJsonArray changes;
  QJsonObject answer;
  for (auto i = first; i < messages.size(); ++i) {
    const auto message = messages.at(i).toObject();
    QJsonObject row{{"role", message.value("role")},
                    {"text", message.value("text")},
                    {"status", message.value("status")},
                    {"runId", message.value("runId")},
                    {"edited", message.value("edited")}};
    row["passageId"] = passageHandle(message["id"].toString());
    for (const auto *field : FollowUpFields)
      row.insert(field, message.value(field));
    if (message["role"] == "user") {
      if (message["canResend"].toBool())
        row["canResend"] = true;
      QJsonArray passages;
      for (const auto &item : message["context"].toArray()) {
        const auto ref = item.toObject();
        if (ref["kind"] == "selection" && ref["passage"].isObject()) {
          auto anchor = ref["passage"].toObject();
          anchor["text"] = ref["text"];
          passages.append(anchor);
        }
      }
      if (!passages.isEmpty())
        row["quotedPassages"] = passages;
      QJsonArray pictures;
      for (const auto &value :
           images::references(message["context"].toArray())) {
        const auto key = QUuid::createUuid().toString(QUuid::WithoutBraces);
        const auto ref = value.toObject();
        ImageKeys.insert(key, {i, ref});
        pictures.append(QJsonObject{{"key", key}, {"title", ref["title"]}});
      }
      if (!pictures.isEmpty())
        row["images"] = pictures;
    }
    if (message["role"] == "assistant") {
      if (message["replyVersionCount"].toInt() > 1) {
        row["replyVersion"] = message["replyVersion"];
        row["replyVersionCount"] = message["replyVersionCount"];
      }
      if (message["status"] == "running" && message["createdAt"].isString())
        row["createdAt"] = message["createdAt"];
      if (const auto summary = turnSummary(message["turnUsage"].toObject());
          !summary.isEmpty())
        row["turnUsage"] = summary;
    }
    if (message["inputKind"] == "steer") {
      row["inputKind"] = "steer";
      if (message["steerReply"].isString())
        row["steerReply"] = message["steerReply"];
    } else if (!answer.isEmpty()) {
      changes.append(answer);
      answer = {};
    }
    if (i >= rekey)
      EditKeys.append(editableMessage(message) ? QUuid::createUuid() : QUuid{});
    const auto key = EditKeys.at(i);
    if (!key.isNull())
      row["editKey"] = key.toString(QUuid::WithoutBraces);
    if (message["role"] == "assistant" && isUpdate(messages, i + 1))
      answer = row;
    else
      changes.append(row);
  }
  if (!answer.isEmpty())
    changes.append(answer);
  Publish({{"type", "messages"}, {"from", first}, {"entries", changes}});
  Published = messages;
}

void HarnessWorkbench::publishExecution(const QString &runId, qsizetype first,
                                        const QJsonArray &rows) {
  Publish({{"type", "execution"},
           {"runId", runId},
           {"from", first},
           {"rows", rows}});
}

void HarnessWorkbench::readExecution(const QString &runId) {
  if (runId.isEmpty() ||
      std::none_of(Published.begin(), Published.end(), [&](const auto &entry) {
        return entry.toObject().value("runId") == runId;
      }))
    return;
  QVariantList records;
  if (!Controller.activeId().isEmpty()) {
    records = Controller.execution(runId);
  } else {
    QString error;
    records = Preview->execution(runId, error);
    if (!error.isEmpty())
      fail(error);
  }
  if (records.isEmpty()) {
    publishExecution(runId, 0, {});
    return;
  }
  for (qsizetype first = 0; first < records.size();
       first += ExecutionRowsPerMessage) {
    const auto end = std::min(first + ExecutionRowsPerMessage, records.size());
    QJsonArray rows;
    for (auto index = first; index < end; ++index)
      rows.append(executionSummary(
          QJsonObject::fromVariantMap(records.at(index).toMap())));
    publishExecution(runId, first, rows);
  }
}

void HarnessWorkbench::navigateEvidence(const QString &id) {
  // Protocol v1 clients without the preview shelf ask for a direct jump.
  auto target = Controller.workbenchEvidence(Preview ? &*Preview : nullptr, id,
                                             /*includePage=*/false);
  if (target.contains("error"))
    return fail(target["error"].toString());
  target["type"] = "navigate";
  Publish(target);
}

void HarnessWorkbench::publishQueue() {
  if (!AnalysisReady)
    return;
  QJsonArray entries;
  for (const auto &value : Controller.pendingInputs()) {
    const auto input = value.toMap();
    QJsonObject row{{"id", input["id"].toString()},
                    {"text", input["text"].toString()}};
    const auto count =
        images::references(input["context"].toJsonArray()).size();
    if (count)
      row["imageCount"] = count;
    entries.append(row);
  }
  const bool paused = !entries.isEmpty() && Controller.queuePaused();
  if (PublishedQueue == entries && QueuePaused == paused)
    return;
  if (PublishedQueue != entries) {
    // A menu on an older revision must not act on the next queued input.
    QueueKeys.clear();
    for (qsizetype i = 0; i < entries.size(); ++i)
      QueueKeys.append(QUuid::createUuid().toString(QUuid::WithoutBraces));
    PublishedQueue = entries;
  }
  QueuePaused = paused;
  for (qsizetype i = 0; i < entries.size(); ++i)
    entries[i] = QJsonObject{
        {"key", QueueKeys.at(i)},
        {"text", entries.at(i).toObject()["text"]},
        {"imageCount", entries.at(i).toObject().value("imageCount")}};
  Publish({{"type", "queue"}, {"paused", paused}, {"entries", entries}});
}

bool HarnessWorkbench::changeQueue(const QJsonArray &args) {
  const auto index = QueueKeys.indexOf(args.at(2).toString());
  if (!AnalysisReady || index < 0 ||
      args.at(0) != Controller.activeProject()["sessionId"].toString())
    return false;
  const auto action = args.at(1).toString();
  const auto id = PublishedQueue.at(index).toObject()["id"].toString();
  const auto text = args.at(3).toString();
  if (action != "edit" && !text.isEmpty())
    return false;
  if (action == "resume")
    return QueuePaused && Controller.resumeInputQueue();
  if (action == "discard") {
    Controller.discardQueuedInput(id);
    return !QueueKeys.contains(args.at(2).toString());
  }
  return Controller.updateQueuedInput(id, action, text, false);
}

void HarnessWorkbench::publishState() {
  if (!Ready || !AnalysisReady)
    return;
  const auto progress = Controller.progress();
  QJsonObject state{
      {"type", "state"},
      {"running", Controller.running()},
      {"activity", progress.isEmpty()
                       ? QString{}
                       : progress.last().toMap().value("activity").toString()}};
  Controller.addWorkbenchGoalStatus(state);
  // Between two goal rounds Stop must still cancel the continuation.
  if (state.value("goalStatus") == "active")
    state["running"] = true;
  // Do not serialize the rest of contextUsage (it can contain previews).
  const auto usage = Controller.contextUsage();
  const auto run = usage.value("run").toMap();
  if (Controller.running()) {
    if (run.value("canSteer").toBool())
      state["steerRun"] = run.value("id").toString();
    state["runId"] = run.value("id").toString();
    state["steps"] = run.value("steps").toLongLong();
    state["receiving"] = run.value("receiving").toBool();
    state["busyTools"] = run.value("activeTools").toInt() > 0;
  } else {
    if ((usage.value("measured").toBool() ||
         usage.value("estimated").toBool()) &&
        usage.value("trigger").toLongLong() > 0) {
      state["tokens"] = usage.value("tokens").toLongLong();
      state["trigger"] = usage.value("trigger").toLongLong();
      state["estimated"] = usage.value("estimated").toBool();
    }
  }
  if (state != PublishedState) {
    Publish(state);
    PublishedState = state;
  }
}

void HarnessWorkbench::bind(const QJsonObject &context) {
  Binding = context;
  QString error;
  Preview =
      WorkbenchConversation::open(Controller.dataDirectory(), Binding, error);
  if (!Preview) {
    fail(error, true);
    return;
  }
  ImageDirectory = Preview->Directory;
  announceReady();
}

ShutdownStatus HarnessWorkbench::prepareShutdown() {
  return Controller.activeId().isEmpty() ? ShutdownStatus::Ready
                                         : Controller.prepareShutdown();
}

void HarnessWorkbench::manageChat(const QString &method,
                                  const QJsonArray &args) {
  if (Controller.running() || Controller.reviewBusy() ||
      !PublishedQueue.isEmpty() ||
      ((Prepared || method == "editAndResend") && !AnalysisReady))
    return fail(Text::tr(
        "The analysis is already running or the session is not ready."));
  QString error;
  if (method != "listChats" && method != "listArchivedChats" &&
      method != "listRelatedChats") {
    const auto unavailable = neverd::harness::HarnessController::tr(
        "This conversation is no longer available.");
    // An empty string identifies the original conversation. It is a
    // real key, not an invitation to fall back to the currently active one.
    const auto expected = args.at(0).toString();
    qsizetype index = -1;
    QJsonObject before;
    const bool copy = method == "forkChat" || method == "rewindChat";
    const bool edit = method == "editMessage" || method == "editAndResend" ||
                      method == "selectReplyVersion";
    const bool saveDraft = method == "saveChatDraft";
    const bool draft =
        saveDraft || method == "restoreChatDraft" || method == "clearChatDraft";
    if (draft) {
      before = Controller.workbenchDraft(Preview ? &*Preview : nullptr);
      if (!before.value("context").toArray().isEmpty() ||
          before.value("recoveryDraft").toBool())
        return fail(unavailable);
      if (saveDraft) {
        const auto text = args.at(1).toString();
        const int cursor = args.at(2).toInt(-1);
        if (text.trimmed().isEmpty() || cursor < 0 || cursor > text.size() ||
            args.at(3).toBool() != !before.isEmpty())
          return fail(unavailable);
      } else if (before.isEmpty()) {
        return fail(unavailable);
      }
    }
    if (copy || edit) {
      const QUuid key(args.at(1).toString());
      index = EditKeys.indexOf(key);
      if (key.isNull() || index < 0)
        return fail(unavailable);
      // Acquiring the editor lock can itself publish a refreshed tail.
      before = Published.at(index).toObject();
    }
    if (Controller.activeId().isEmpty()) {
      if (expected != Preview->Index.Active)
        return fail(unavailable);
      if (!Controller.openWorkbenchChats(*Preview, error))
        return fail(error, true);
    }
    const auto project = Controller.activeId();
    if (expected != Controller.activeProject()["sessionId"].toString())
      return fail(unavailable);
    if (draft) {
      // Another window may have replaced a saved copy between the read-only
      // preview and the first action which acquired this project's lock.
      if (before != Controller.workbenchDraft(nullptr))
        return fail(unavailable);
      QJsonObject result{{"type", "chat_draft"},
                         {"session", expected},
                         {"action", method},
                         {"hasSavedDraft", method != "clearChatDraft"}};
      if (method == "restoreChatDraft") {
        result["text"] = before.value("text");
        result["cursor"] = before.value("cursor");
      } else if (!Controller.storeWorkbenchDraft(
                     saveDraft ? args.at(1).toString() : QString{},
                     saveDraft ? args.at(2).toInt() : 0)) {
        return; // The controller reports the write failure.
      }
      Publish(result);
      return;
    }
    if (method == "newChat" || method == "switchChat") {
      const bool changed =
          method == "newChat"
              ? Controller.createSession(project)
              : Controller.selectSession(project, args.at(1).toString());
      if (!changed)
        return fail(unavailable);
      if (!Controller.activateWorkbenchChat(error))
        return fail(error, true);
    } else if (copy) {
      // Opening the editor may have replaced an older, read-only preview.
      // A changed prefix invalidates the cut even when the last text matches.
      if (EditKeys.value(index) != QUuid(args.at(1).toString()) ||
          !Controller.copyWorkbenchChat(index, method == "rewindChat"))
        return fail(neverd::harness::HarnessController::tr(
            "The conversation changed. Preview the branch again."));
      if (!Controller.activateWorkbenchChat(error))
        return fail(error, true);
    } else if (method == "archiveChat" || method == "restoreChat") {
      const auto id = args.at(1).toString();
      const bool archive = method == "archiveChat";
      if (!(archive ? Controller.archiveSession(project, id)
                    : Controller.restoreSession(project, id)))
        return fail(unavailable);
      if (archive && id == expected && !Controller.activateWorkbenchChat(error))
        return fail(error, true);
    } else if (method == "setChatPrompts") {
      const auto target = args.size() == 4 ? args.last().toString() : expected;
      if (!Controller.updateWorkbenchPromptSettings(
              target, args.at(1).toObject(), args.at(2).toObject(), error))
        return fail(error);
      publishPrompts(method, expected, target);
      return;
    } else if (method == "deleteChat" || method == "clearChats") {
      const bool clear = method == "clearChats";
      QStringList ids;
      if (clear) {
        for (const auto &id : args.at(1).toArray()) {
          if (!id.isString())
            return fail(unavailable);
          ids.append(id.toString());
        }
      } else {
        ids.append(args.at(1).toString());
      }
      if (!Controller.deleteWorkbenchChats(ids, clear))
        return; // The controller signaled the reason.
      if (ids.contains(expected) && !Controller.activateWorkbenchChat(error))
        return fail(error, true);
    } else if (method == "renameChat" || method == "pinChat") {
      const auto target = args.size() == 3 ? args.last().toString() : expected;
      const bool changed = method == "renameChat"
                               ? Controller.renameSession(project, target, {},
                                                          args.at(1).toString())
                               : Controller.setSessionPinned(
                                     project, target, args.at(1).toBool());
      if (!changed)
        return; // The controller already signaled the reason.
    } else if (edit) {
      // Another window may have changed the saved transcript while this
      // was a read-only preview. Check the key again: changing even a
      // prefix of a reply changes the context in which it would be sent.
      const auto messages = Controller.messages();
      if (index >= messages.size() ||
          EditKeys.value(index) != QUuid(args.at(1).toString()))
        return fail(unavailable);
      const auto current =
          QJsonObject::fromVariantMap(messages.at(index).toMap());
      if (!editableMessage(current) || !sameEditContext(current, before))
        return fail(unavailable);
      const auto id = current["id"].toString();
      // Resolve the edit once. A preflight error leaves the editor open;
      // a failure after publication is part of the new, switchable reply.
      QString failure;
      QScopedValueRollback capture(ActionError, &failure);
      bool accepted;
      if (method == "selectReplyVersion") {
        accepted =
            current["role"] == "assistant" &&
            Controller.selectReplyVersion(id, args.at(2).toInt(-1), false);
      } else if (method == "editAndResend") {
        accepted = current["canResend"].toBool() &&
                   Controller.editAndResend(id, args.at(2).toString(), false);
      } else {
        accepted = Controller.editMessage(id, args.at(2).toString(), false);
      }
      if (!accepted)
        return fail(failure.isEmpty() ? unavailable : failure);
    }
    publishMessages();
    publishState();
  }
  using Scope = HarnessController::ChatScope;
  const auto scope = method == "listRelatedChats"    ? Scope::Related
                     : method == "listArchivedChats" ? Scope::Archived
                                                     : Scope::Current;
  auto result =
      Controller.chatList(Preview ? &*Preview : nullptr, scope, error);
  if (!error.isEmpty())
    return fail(error);
  if (method == "forkChat" || method == "rewindChat" || method == "newChat" ||
      method == "switchChat" || method == "deleteChat" ||
      method == "clearChats" || method == "archiveChat" ||
      method == "restoreChat") {
    GoalPreview = {};
    AdvisorServer.clear();
    Controller.addWorkbenchModels(result, Preview ? &*Preview : nullptr);
    Controller.addWorkbenchGoalStatus(result);
  }
  result["hasSavedDraft"] =
      !Controller.workbenchDraft(Preview ? &*Preview : nullptr).isEmpty();
  result["type"] = "chats";
  result["action"] = method;
  Publish(result);
}

void HarnessWorkbench::publishPrompts(const QString &method,
                                      const QString &active,
                                      const QString &id) {
  QString error;
  const auto layers = Controller.workbenchPromptSettings(
      Preview ? &*Preview : nullptr, active, id, error);
  if (!error.isEmpty())
    return fail(error);
  Publish({{"type", "chat_prompts"},
           {"action", method},
           {"session", active},
           {"target", id},
           {"layers", layers}});
}

QJsonObject HarnessWorkbench::chatTask(const QString &method,
                                       const QJsonArray &args) {
  const auto unavailable = neverd::harness::HarnessController::tr(
      "This conversation is no longer available.");
  const auto *preview = Preview ? &*Preview : nullptr;
  if (!Ready)
    return {{"error", unavailable}};
  const auto session = Controller.activeId().isEmpty()
                           ? preview->Index.Active
                           : Controller.activeProject()["sessionId"].toString();
  if (args.first() != session)
    return {{"error", unavailable}};

  QString error;
  if (method == "passageThread") {
    const auto request = args.at(1).toObject().toVariantMap();
    const auto action = request.value("action").toString();
    if (action == "send" && !AnalysisReady)
      return {{"error", unavailable}};
    if (Controller.activeId().isEmpty()) {
      if (action == "open")
        return QJsonObject::fromVariantMap(
            Controller.workbenchPassage(*preview, request));
      if (action != "save" || !Controller.openWorkbenchChats(*preview, error))
        return {{"error", error.isEmpty() ? unavailable : error}};
      if (Controller.activeProject()["sessionId"].toString() != session)
        return {{"error", unavailable}};
    }
    return QJsonObject::fromVariantMap(Controller.passageThread(request));
  }
  if (method == "chatGoal") {
    // Keep the persistent goal id and review evidence inside the runtime.
    // Opening a sheet does not claim the writer or start a paid round.
    GoalPreview = Controller.workbenchGoal(preview, error);
    if (!error.isEmpty())
      return {{"error", error}};
    QJsonObject form;
    for (const auto *key :
         {"status", "objective", "summary", "nextStep", "error", "tokenBudget",
          "roundLimit", "usedTokens", "rounds", "estimated",
          "reviewLimitReached", "defaultTokenBudget", "defaultRoundLimit"})
      form.insert(key, GoalPreview.value(key));
    return {{"form", form}};
  }
  if (method == "chatAdvisor") {
    auto form = Controller.workbenchAdvisor(AdvisorServer, error);
    if (!error.isEmpty())
      return {{"error", error}};
    return {{"form", form}};
  }
  if (!AnalysisReady)
    return {{"error", unavailable}};
  const auto values = args.at(1).toObject();
  if (method == "askAdvisor") {
    const auto request = values["requestId"].toString();
    const auto model = values["model"].toString().trimmed();
    const auto text = values["text"].toString().trimmed();
    if (request.isEmpty() || model.isEmpty() || text.isEmpty() ||
        AdvisorServer.isEmpty())
      return {{"error", neverd::harness::HarnessController::tr(
                            "Check the advisor request and try again.")}};
    Controller.askAdvisor(request, AdvisorServer, model, text);
    return {};
  }

  // The conversation may have changed while a reader was looking at a
  // preview. Never replace or resume a different objective after prepare.
  const auto current = Controller.workbenchGoal(nullptr, error);
  if (GoalPreview.isEmpty() || GoalPreview["id"] != current["id"])
    return {{"error", unavailable}};
  if (method == "pauseGoal") {
    if (current["status"] != "active" || GoalPreview["status"] != "active")
      return {{"error", unavailable}};
    Controller.pauseGoal();
    return {};
  }
  if (Controller.running() || Controller.reviewBusy() ||
      !Controller.pendingInputs().isEmpty() || current["status"] == "active" ||
      GoalPreview != current)
    return {{"error", unavailable}};

  const auto objective = values["objective"].toString();
  const auto tokens = values["tokenBudget"].toInteger(-1);
  const auto rounds = values["roundLimit"].toInt(-1);
  QScopedValueRollback capture(ActionError, &error);
  const bool accepted =
      method == "startGoal"
          ? Controller.startGoal(objective, tokens, rounds)
          : Controller.updateGoal(objective, tokens, rounds) &&
                Controller.resumeGoal();
  if (!accepted)
    return {{"error", error.isEmpty() ? unavailable : error}};
  GoalPreview = {};
  return {};
}

std::optional<QJsonValue> HarnessWorkbench::dispatch(const QString &method,
                                                     const QJsonArray &args) {
  // Batch parts and the final submit must be consecutive, in order, and
  // belong to the active chat. Any other request abandons the batch.
  auto batch = std::exchange(Batch, {});
  if (((method == "chatGoal" || method == "chatAdvisor") && args.size() == 1 &&
       args.first().isString()) ||
      ((method == "startGoal" || method == "updateGoal" ||
        method == "pauseGoal" || method == "askAdvisor" ||
        method == "passageThread") &&
       args.size() == 2 && args.first().isString() && args.at(1).isObject()))
    return chatTask(method, args);
  if (method == "cancelAdvisor" && args.size() == 1 &&
      args.first().isString()) {
    Controller.cancelAdvisor(args.first().toString());
    return QJsonValue{};
  }
  if (method == "readImage" && args.size() == 1 && args.first().isString()) {
    const auto key = ImageKeys.constFind(args.first().toString());
    if (key == ImageKeys.cend())
      return QJsonObject{};
    QString error;
    const auto data = images::read(ImageDirectory, key->second, error);
    if (data.isEmpty())
      return QJsonObject{{"error", error}};
    return QJsonObject{{"png", QString::fromLatin1(data.toBase64())}};
  }
  if (method == "stageImage" || method == "sendImages") {
    const auto session = args.at(0).toString();
    const auto id = args.at(1).toString();
    const auto index = args.at(2).toInt(-1);
    const bool current =
        AnalysisReady && args.at(0).isString() &&
        session == Controller.activeProject()["sessionId"].toString() &&
        !QUuid(id).isNull();
    const bool matches = current && batch.Id == id &&
                         batch.Session == session &&
                         index == batch.Uploads.size();
    if (method == "stageImage") {
      if (args.size() != 5 || !current || index < 0 ||
          index >= kImagesPerInput || (index && !matches) ||
          !args.at(3).isString() || args.at(3).toString().size() > 255 ||
          !args.at(4).isString() ||
          args.at(4).toString().size() > ((kImageStoredBytes + 2) / 3) * 4)
        return false;
      if (!index)
        batch = {id, session, {}};
      batch.Uploads.append(
          QJsonObject{{"title", args.at(3)}, {"png", args.at(4)}});
      Batch = std::move(batch);
      return true;
    }
    const auto mode = args.at(3).toString();
    if (!matches || !index || args.size() != 7 || !args.at(4).isString() ||
        !args.at(5).isObject() ||
        !(mode == "send" ? !Controller.running() && !QueuePaused &&
                               (args.at(6).isNull() || args.at(6).isString())
                         : mode == "queue" && args.at(6).isNull() &&
                               (Controller.running() || QueuePaused))) {
      fail(Text::tr(
          "The question or its captured analysis context is unavailable."));
      return false;
    }
    return submit(args.at(4).toString().trimmed(), args.at(5).toObject(), mode,
                  args.at(6), batch.Uploads);
  }
  if (method == "stop" && args.isEmpty()) {
    Controller.cancelRun();
    return QJsonValue{};
  }
  if (method == "followUp" && (args.size() == 4 || args.size() == 5) &&
      args.at(0).isString() && args.at(1).isString() && args.at(2).isString() &&
      args.at(3).isObject()) {
    const auto mode = args.at(1).toString();
    if (!AnalysisReady ||
        args.at(0) != Controller.activeProject()["sessionId"].toString() ||
        (mode == "steer"
             ? args.size() != 5 || args.at(4).toString().isEmpty() ||
                   args.at(4) != PublishedState.value("steerRun")
             : mode != "queue" || args.size() != 4) ||
        (!Controller.running() && !(mode == "queue" && QueuePaused))) {
      fail(Text::tr(
          "The analysis is already running or the session is not ready."));
      return false;
    }
    return submit(args.at(2).toString().trimmed(), args.at(3).toObject(), mode);
  }
  if (method == "steerQueued" && args.size() == 3 && args.at(0).isString() &&
      args.at(1).isString() && args.at(2).isString()) {
    const auto index = QueueKeys.indexOf(args.at(1).toString());
    // Check both the row version and the turn the user was reading. An
    // update must never land on the next turn when a menu outlives this one.
    const bool moved =
        AnalysisReady && index >= 0 &&
        args.at(0) == Controller.activeProject()["sessionId"].toString() &&
        Controller.steerQueuedInput(
            PublishedQueue.at(index).toObject()["id"].toString(),
            args.at(2).toString(), false);
    if (!moved)
      fail(Text::tr(
          "The queue changed. Check the pending messages and try again."));
    return moved;
  }
  if (method == "changeQueue" && args.size() == 4 && args.at(0).isString() &&
      args.at(1).isString() && args.at(2).isString() && args.at(3).isString()) {
    const bool changed = changeQueue(args);
    if (!changed)
      fail(Text::tr(
          "The queue changed. Check the pending messages and try again."));
    return changed;
  }
  if ((method == "previewEvidence" || method == "locateEvidence") &&
      args.size() == 2 && args.at(0).isString() && args.at(1).isString()) {
    const auto active =
        Controller.activeId().isEmpty() && Preview
            ? Preview->Index.Active
            : Controller.activeProject()["sessionId"].toString();
    if (args.at(0) != active)
      return QJsonObject{
          {"error", neverd::harness::HarnessController::tr(
                        "This conversation is no longer available.")}};
    return Controller.workbenchEvidence(Preview ? &*Preview : nullptr,
                                        args.at(1).toString(),
                                        method == "previewEvidence");
  }
  if (method == "chatUsage" && args.size() == 1 && args.at(0).isString()) {
    QString error;
    const auto id = args.at(0).toString();
    const auto totals =
        Controller.workbenchUsage(Preview ? &*Preview : nullptr, id, error);
    if (!error.isEmpty()) {
      fail(error);
      return false;
    }
    return QJsonObject{{"session", id}, {"totals", totals}};
  }
  // The first argument is always the expected active session. Optional
  // final row keys let a newer client act on the clicked history entry.
  const auto forRow = [&](qsizetype count) {
    return (args.size() == count ||
            (args.size() == count + 1 && args.last().isString())) &&
           args.first().isString();
  };
  if (method == "chatPrompts" && forRow(1)) {
    publishPrompts(method, args.first().toString(), args.last().toString());
    return QJsonValue{};
  }
  if (((method == "listChats" || method == "listArchivedChats" ||
        method == "listRelatedChats") &&
       args.isEmpty()) ||
      (method == "setChatPrompts" && forRow(3) && args.at(1).isObject() &&
       args.at(2).isObject()) ||
      (method == "saveChatDraft" && args.size() == 4 && args.at(0).isString() &&
       args.at(1).isString() && args.at(2).isDouble() && args.at(3).isBool()) ||
      ((method == "newChat" || method == "restoreChatDraft" ||
        method == "clearChatDraft") &&
       args.size() == 1 && args.at(0).isString()) ||
      (method == "clearChats" && args.size() == 2 && args.at(0).isString() &&
       args.at(1).isArray()) ||
      (method == "renameChat" && forRow(2) && args.at(1).isString()) ||
      ((method == "switchChat" || method == "forkChat" ||
        method == "rewindChat" || method == "deleteChat" ||
        method == "archiveChat" || method == "restoreChat") &&
       args.size() == 2 && args.at(0).isString() && args.at(1).isString()) ||
      (method == "pinChat" && forRow(2) && args.at(1).isBool()) ||
      (args.size() == 3 && args.at(0).isString() && args.at(1).isString() &&
       (((method == "editMessage" || method == "editAndResend") &&
         args.at(2).isString()) ||
        (method == "selectReplyVersion" && args.at(2).isDouble())))) {
    manageChat(method, args);
    return QJsonValue{};
  }
  if (method == "listChatModels" && args.size() == 2 && args.at(0).isString() &&
      args.at(1).toInt() > 0) {
    Controller.requestWorkbenchModelList(Preview ? &*Preview : nullptr,
                                         args.at(0).toString(),
                                         args.at(1).toInt());
    return QJsonValue{};
  }
  if (method == "cancelChatModels" && args.isEmpty()) {
    Controller.cancelModelList();
    return QJsonValue{};
  }
  if (method == "cancelChatModelRefresh" && args.isEmpty()) {
    Controller.cancelModelLookup();
    return QJsonValue{};
  }
  if ((method == "modelOptions" && args.isEmpty()) ||
      (method == "setSessionModel" && args.size() == 2 &&
       args.at(0).isString() && args.at(1).isObject())) {
    const auto *preview = Preview ? &*Preview : nullptr;
    if (method == "setSessionModel") {
      QString error;
      if (!Controller.updateWorkbenchModel(preview, args.at(0).toString(),
                                           args.at(1).toObject(), error)) {
        fail(error);
        return QJsonValue{};
      }
    }
    QJsonObject result;
    Controller.addWorkbenchModels(result, preview, /*readSettings=*/true);
    result["type"] = "model_options";
    result["action"] = method;
    Publish(result);
    return QJsonValue{};
  }
  if (method == "refreshModel" && args.isEmpty()) {
    if (!AnalysisReady || Controller.running()) {
      fail(Text::tr(
          "The analysis is already running or the session is not ready."));
      return QJsonValue{};
    }
    AnalysisReady = false;
    QString error;
    if (!Controller.reloadWorkbenchModel(error))
      fail(error, true);
    else
      finishPreparation();
    return QJsonValue{};
  }
  if (args.size() == 1 && args.at(0).isString()) {
    const auto value = args.at(0).toString();
    if (method == "prepare")
      prepare(value);
    else if (method == "execution")
      readExecution(value);
    else if (method == "evidence")
      navigateEvidence(value);
    else
      return std::nullopt;
    return QJsonValue{};
  }
  if (method != "send" ||
      !(args.size() == 2 || (args.size() == 3 && args.at(2).isString())) ||
      !args.at(0).isString() || !args.at(1).isObject())
    return std::nullopt;
  if (!AnalysisReady || Controller.running()) {
    fail(Text::tr(
        "The analysis is already running or the session is not ready."));
    return QJsonValue{};
  }
  submit(args.at(0).toString().trimmed(), args.at(1).toObject(), method,
         args.at(2));
  return QJsonValue{};
}

bool HarnessWorkbench::submit(const QString &text, const QJsonObject &context,
                              const QString &mode, const QJsonValue &effort,
                              const QJsonArray &uploads) {
  if ((text.isEmpty() && uploads.isEmpty()) ||
      context.value("epoch") != Binding.value("epoch") ||
      context.value("project_id") != Binding.value("project_id")) {
    fail(Text::tr(
        "The question or its captured analysis context is unavailable."));
    return false;
  }
  QString error;
  if (effort.isString() &&
      !Controller.setWorkbenchEffort(effort.toString(), error)) {
    fail(error);
    return false;
  }
  QString captured;
  const auto function = context.value("function_address").toString();
  const auto address = context.value("address").toString();
  const auto selection = context.value("selection_text").toString();
  if (Binding.contains("document")) {
    if (context.value("document") != Binding.value("document") ||
        context.value("sha256") != Binding.value("sha256")) {
      fail(Text::tr(
          "The question or its captured analysis context is unavailable."));
      return false;
    }
    // Position and selection are optional. Never send the workbench path,
    // the attachment credential or a native address for a VM program.
    const auto selected = context.value("document_selection").toObject();
    if (!selected.isEmpty()) {
      QJsonObject position;
      for (const auto *field :
           {"component", "function", "offset", "pc", "original_line"})
        if (selected[field].toInteger(-1) >= 0)
          position.insert(field, selected[field]);
      for (const auto *field : {"component_name", "name"})
        if (selected[field].isString())
          position.insert(field, selected[field]);
      const auto view = selected["view"];
      if (view == "source" || view == "instructions")
        position.insert("view", view);
      QJsonObject excerpt{{"document", Binding.value("document")},
                          {"position", position}};
      if (!selection.isEmpty())
        excerpt.insert("selection", selection);
      captured = QString::fromUtf8(
          QJsonDocument(excerpt).toJson(QJsonDocument::Compact));
    }
  } else if (!function.isEmpty() || !address.isEmpty() ||
             !selection.isEmpty()) {
    captured = QStringLiteral("Function: %1\nAddress: %2\nRevision: %3\n%4")
                   .arg(function, address, context.value("revision").toString(),
                        selection);
  }
  const bool initial = mode == "send";
  const bool accepted = Controller.submitWorkbenchInput(
      text, captured, Text::tr("Captured workbench context"),
      initial ? QStringLiteral("queue") : mode, uploads,
      context.value("quotedPassages").toArray());
  // Only a validated send can need the legacy idle notification. A
  // preflight error already ended the turn; a second terminal state would
  // clear its explanation and look like the end of the next request.
  if (initial && !accepted && uploads.isEmpty())
    Publish({{"type", "state"}, {"running", false}});
  return accepted;
}

} // namespace neverd::harness
