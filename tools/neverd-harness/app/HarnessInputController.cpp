//===- HarnessInputController.cpp - Queued and steering conversation input --===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
#include "HarnessController.h"

namespace neverd::harness {
bool HarnessController::commitConversation(const SessionKey &session,
                                           const QJsonObject &value) {
  QString error;
  const auto *project = findProject(session.ProjectId);
  if (!project)
    return false;
  if (!ProjectStore::saveConversation(*project, value, error, session.Id)) {
    emit operationError(error);
    return false;
  }
  const bool firstMessage =
      Conversations.value(session)["messages"].toArray().isEmpty() &&
      !value["messages"].toArray().isEmpty();
  Conversations[session] = value;
  if (firstMessage)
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
  if (!project || draft().trimmed().isEmpty() ||
      (!objectId.isEmpty() && !findObject(*project, objectId)))
    return false;
  if (mode != "queue" && mode != "steer") {
    emit operationError(tr("Unknown message send mode."));
    return false;
  }
  const auto input = ConversationInput::capture(
      draft(), objectId, activeConversation()["context"].toArray(), verbatim);
  auto value = activeConversation();
  value["draft"] = "";
  value["context"] = QJsonArray{};
  if (mode == "steer" && running()) {
    if (Runtimes[activeSession()]->compactOnly())
      return false;
    if (Runtimes[activeSession()]->selectedObjectId() != objectId) {
      emit operationError(tr("The running analysis keeps its object scope. "
                             "Queue messages for another object for the next "
                             "round."));
      return false;
    }
    auto messages = value["messages"].toArray();
    auto message = input.message("pending");
    message["inputKind"] = "steer";
    messages.append(message);
    value["messages"] = messages;
    if (!commitConversation(activeSession(), value))
      return false;
    QString error;
    if (!Runtimes[activeSession()]->steer(input.Id, input.prompt(), error,
                                          input.Text)) {
      updateAnswer(activeSession(), input.Id, input.Text, "failed", false);
      emit operationError(error);
      return false;
    }
    return true;
  }
  auto pending = value["pendingInputs"].toArray();
  pending.append(input.toJson());
  value["pendingInputs"] = pending;
  value["queuePaused"] = false;
  if (!commitConversation(activeSession(), value))
    return false;
  // Explicit queued work takes precedence over an automatically scheduled goal
  // round, without cancelling the round already in progress.
  pauseSessionGoal(activeSession());
  return running() || dispatchQueuedInput(activeSession());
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
void HarnessController::setQueuePaused(const SessionKey &session, bool paused) {
  auto value = Conversations.value(session);
  value["queuePaused"] = paused;
  commitConversation(session, value);
}
void HarnessController::discardQueuedInput(const QString &id) {
  auto value = activeConversation();
  auto pending = value["pendingInputs"].toArray();
  for (qsizetype i = 0; i < pending.size(); ++i)
    if (pending[i].toObject()["id"] == id) {
      pending.removeAt(i);
      value["pendingInputs"] = pending;
      commitConversation(activeSession(), value);
      return;
    }
}
bool HarnessController::resumeInputQueue() {
  if (!findProject(ActiveId) || running())
    return false;
  setQueuePaused(activeSession(), false);
  pauseSessionGoal(activeSession());
  return dispatchQueuedInput(activeSession());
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
