//===- HarnessWorkbench.cpp - Headless workbench conversation -----------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//

#include "HarnessWorkbench.h"

#include "client/HarnessProtocol.h"

#include <QCoreApplication>
#include <QJsonArray>
#include <algorithm>
#include <utility>

namespace neverd::harness {
namespace {
// HarnessWorkbench has no Q_OBJECT; its own tr() would use the QObject context.
struct Text {
  Q_DECLARE_TR_FUNCTIONS(neverd::harness::HarnessWorkbench)
};

constexpr qsizetype ExecutionRowsPerMessage = 64;

bool editableMessage(const QJsonObject &message) {
  const auto status = message["status"];
  return (message["role"] == "user" || message["role"] == "assistant") &&
         !message["id"].toString().isEmpty() &&
         !message["inherited"].toBool() &&
         message["goalId"].toString().isEmpty() &&
         message["inputKind"] != "steer" && status != "snapshot" &&
         status != "pending" && status != "running" && status != "save_pending";
}

QJsonObject executionSummary(const QJsonObject &record) {
  QJsonObject summary;
  for (const auto *field :
       {"label", "name", "address", "state", "elapsedMs", "evidenceId"})
    summary.insert(field, record.value(field));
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
  connect(&Controller, &HarnessController::operationError, this,
          [this](const QString &error) { fail(error); });
  connect(&Controller, &HarnessController::messagesChanged, this,
          [this] { publishMessages(); });
  connect(&Controller, &HarnessController::conversationChanged, this,
          [this] { publishQueue(); });
  connect(&Controller, &HarnessController::runChanged, this,
          [this] { publishState(); });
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
      {"chatControls", true},
      {"historyControls", true},
      {"archiveControls", true},
      {"queueControls", true},
      {"threadControls", true},
      {"usageControls", true},
      {"localPromptControls", true},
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
  EditKeys.resize(tail["from"].toInteger());
  QJsonArray changes;
  for (const auto &entry : tail["entries"].toArray()) {
    const auto message = entry.toObject();
    QJsonObject row{{"role", message.value("role")},
                    {"text", message.value("text")},
                    {"status", message.value("status")},
                    {"runId", message.value("runId")},
                    {"edited", message.value("edited")}};
    const auto key = editableMessage(message) ? QUuid::createUuid() : QUuid{};
    EditKeys.append(key);
    if (!key.isNull())
      row["editKey"] = key.toString(QUuid::WithoutBraces);
    changes.append(row);
  }
  Publish({{"type", "messages"}, {"from", tail["from"]}, {"entries", changes}});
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
  if (Prepared) {
    if (!Controller.openEvidence(id))
      return;
    const auto location = Controller.attachedEvidenceLocation();
    if (!location.isEmpty()) {
      Publish({{"type", "navigate"},
               {"address", location["address"]},
               {"revision", location["revision"]}});
      return;
    }
  } else {
    return fail(Preview->evidenceIssue(id));
  }
  fail(HarnessController::historicalEvidence());
}

void HarnessWorkbench::publishQueue() {
  if (!AnalysisReady)
    return;
  QJsonArray entries;
  for (const auto &value : Controller.pendingInputs()) {
    const auto input = value.toMap();
    entries.append(QJsonObject{{"id", input["id"].toString()},
                               {"text", input["text"].toString()}});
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
    entries[i] = QJsonObject{{"key", QueueKeys.at(i)},
                             {"text", entries.at(i).toObject()["text"]}};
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
  // Do not serialize the rest of contextUsage (it can contain previews).
  if (!Controller.running()) {
    const auto usage = Controller.contextUsage();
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
  announceReady();
}

ShutdownStatus HarnessWorkbench::prepareShutdown() {
  return Controller.activeId().isEmpty() ? ShutdownStatus::Ready
                                         : Controller.prepareShutdown();
}

void HarnessWorkbench::manageChat(const QString &method,
                                  const QJsonArray &args) {
  if (Controller.running() || Controller.reviewBusy() ||
      !PublishedQueue.isEmpty() || (Prepared && !AnalysisReady))
    return fail(Text::tr(
        "The analysis is already running or the session is not ready."));
  QString error;
  if (method != "listChats" && method != "listArchivedChats") {
    const auto unavailable = neverd::harness::HarnessController::tr(
        "This conversation is no longer available.");
    // An empty string identifies the original conversation. It is a
    // real key, not an invitation to fall back to the currently active one.
    const auto expected = args.at(0).toString();
    qsizetype index = -1;
    QJsonObject before;
    const bool copy = method == "forkChat" || method == "rewindChat";
    if (copy || method == "editMessage") {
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
      if (!Controller.updateWorkbenchPromptSettings(
              args.at(1).toObject(), args.at(2).toObject(), error))
        return fail(error);
      publishPrompts(method, expected);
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
    } else if (method == "renameChat") {
      if (!Controller.renameSession(project, expected, {},
                                    args.at(1).toString()))
        return; // The controller already signaled the reason.
    } else if (method == "pinChat") {
      if (!Controller.setSessionPinned(project, expected, args.at(1).toBool()))
        return;
    } else if (method == "editMessage") {
      // Another window may have changed the saved transcript while this
      // was a read-only preview. Never redirect an edit by row number.
      const auto messages = Controller.messages();
      if (index >= messages.size())
        return fail(unavailable);
      const auto current =
          QJsonObject::fromVariantMap(messages.at(index).toMap());
      if (!editableMessage(current) || current["id"] != before["id"] ||
          current["text"] != before["text"] ||
          !Controller.editMessage(before["id"].toString(),
                                  args.at(2).toString(), false))
        return fail(unavailable);
    }
    publishMessages();
    publishState();
  }
  auto result = Controller.workbenchChats(Preview ? &*Preview : nullptr,
                                          method == "listArchivedChats", error);
  if (!error.isEmpty())
    return fail(error);
  if (method == "forkChat" || method == "rewindChat" || method == "newChat" ||
      method == "switchChat" || method == "deleteChat" ||
      method == "clearChats" || method == "archiveChat" ||
      method == "restoreChat")
    Controller.addWorkbenchModels(result, Preview ? &*Preview : nullptr);
  result["type"] = "chats";
  result["action"] = method;
  Publish(result);
}

void HarnessWorkbench::publishPrompts(const QString &method,
                                      const QString &id) {
  QString error;
  const auto layers = Controller.workbenchPromptSettings(
      Preview ? &*Preview : nullptr, id, error);
  if (!error.isEmpty())
    return fail(error);
  Publish({{"type", "chat_prompts"},
           {"action", method},
           {"session", id},
           {"layers", layers}});
}

std::optional<QJsonValue> HarnessWorkbench::dispatch(const QString &method,
                                                     const QJsonArray &args) {
  if (method == "stop" && args.isEmpty()) {
    Controller.cancelRun();
    return QJsonValue{};
  }
  if (method == "followUp" && args.size() == 4 && args.at(0).isString() &&
      args.at(1).isString() && args.at(2).isString() && args.at(3).isObject()) {
    const auto mode = args.at(1).toString();
    if (!AnalysisReady ||
        args.at(0) != Controller.activeProject()["sessionId"].toString() ||
        (mode != "queue" && mode != "steer") ||
        (!Controller.running() && !(mode == "queue" && QueuePaused))) {
      fail(Text::tr(
          "The analysis is already running or the session is not ready."));
      return false;
    }
    return submit(args.at(2).toString().trimmed(), args.at(3).toObject(), mode);
  }
  if (method == "changeQueue" && args.size() == 4 && args.at(0).isString() &&
      args.at(1).isString() && args.at(2).isString() && args.at(3).isString()) {
    const bool changed = changeQueue(args);
    if (!changed)
      fail(Text::tr(
          "The queue changed. Check the pending messages and try again."));
    return changed;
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
  if (method == "chatPrompts" && args.size() == 1 && args.at(0).isString()) {
    publishPrompts(method, args.at(0).toString());
    return QJsonValue{};
  }
  if (((method == "listChats" || method == "listArchivedChats") &&
       args.isEmpty()) ||
      (method == "setChatPrompts" && args.size() == 3 &&
       args.at(0).isString() && args.at(1).isObject() &&
       args.at(2).isObject()) ||
      (method == "newChat" && args.size() == 1 && args.at(0).isString()) ||
      (method == "clearChats" && args.size() == 2 && args.at(0).isString() &&
       args.at(1).isArray()) ||
      ((method == "switchChat" || method == "renameChat" ||
        method == "forkChat" || method == "rewindChat" ||
        method == "deleteChat" || method == "archiveChat" ||
        method == "restoreChat") &&
       args.size() == 2 && args.at(0).isString() && args.at(1).isString()) ||
      (method == "pinChat" && args.size() == 2 && args.at(0).isString() &&
       args.at(1).isBool()) ||
      (method == "editMessage" && args.size() == 3 && args.at(0).isString() &&
       args.at(1).isString() && args.at(2).isString())) {
    manageChat(method, args);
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
                              const QString &mode, const QJsonValue &effort) {
  if (text.isEmpty() || context.value("epoch") != Binding.value("epoch") ||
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
  if (!function.isEmpty() || !address.isEmpty() || !selection.isEmpty()) {
    captured = QStringLiteral("Function: %1\nAddress: %2\nRevision: %3\n%4")
                   .arg(function, address, context.value("revision").toString(),
                        selection);
  }
  const bool initial = mode == "send";
  const bool accepted = Controller.submitWorkbenchInput(
      text, captured, Text::tr("Captured workbench context"),
      initial ? QStringLiteral("queue") : mode);
  // Only a validated send can need the legacy idle notification. A
  // preflight error already ended the turn; a second terminal state would
  // clear its explanation and look like the end of the next request.
  if (initial && !accepted)
    Publish({{"type", "state"}, {"running", false}});
  return accepted;
}

} // namespace neverd::harness
