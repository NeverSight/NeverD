//===- HarnessSideChatController.cpp - Side conversation routing
//-----------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// Side conversations branch from a single project conversation and have their
/// own runtime/history.
//===----------------------------------------------------------------------===//
#include "HarnessController.h"

#include <QDir>
#include <QFileInfo>
#include <QUuid>

namespace neverd::harness {
QStringList
HarnessController::projectSideChatIds(const QString &projectId) const {
  QStringList ids;
  for (const auto &id : SessionIndexes.value(projectId).Ids)
    ids.append(SideChatIds.value({projectId, id}));
  return ids;
}
SideChat *HarnessController::sideChat() const {
  return SideChats.value(ActiveId + '/' + ActiveSideIds.value(activeSession()));
}
QVariantList HarnessController::sideChats() const {
  QVariantList result;
  for (const auto &id : SideChatIds.value(activeSession())) {
    const auto *chat = SideChats.value(ActiveId + '/' + id);
    result.append(QVariantMap{
        {"id", id}, {"title", chat->title()}, {"running", chat->running()}});
  }
  return result;
}
void HarnessController::connectSideChat(SideChat *chat,
                                        const SessionKey &session) {
  const auto &projectId = session.ProjectId;
  chat->ImportObject = objectImportFor(session, chat->id());
  chat->AutomaticTitles = AutomaticTitles;
  connect(chat, &SideChat::memorySource, this,
          [this, projectId](const QJsonObject &source) {
            queueMemory(projectId, source);
          });
  connect(chat, &SideChat::artifactsChanged, this,
          &HarnessController::reviewChanged);
  connect(chat, &SideChat::nextInputRequested, this, [this, chat, projectId] {
    if (WritingProjects.contains(projectId)) {
      chat->cancel();
      return;
    }
    chat->WorkerPath = resolveWorker();
    chat->UseMemory = UseMemory;
    chat->GenerateMemory = GenerateMemory;
    if (chat->pendingInputs().isEmpty() || chat->running() ||
        chat->queuePaused())
      return;
    QString error, key;
    const auto *project = findProject(projectId);
    foregroundStarted();
    if (!Profile.validate(error) || !readModelKey(key, error) ||
        !chat->startNext(Profile, std::move(key), resolveMcp(),
                         sharedMemoryFor(*project), error)) {
      chat->cancel();
      if (!error.isEmpty())
        emit operationError(error);
    }
  });
  connect(chat, &SideChat::operationError, this,
          &HarnessController::operationError);
  connect(chat, &SideChat::compacted, this,
          [this, chat](const QString &result) {
            if (sideChat() == chat)
              emit notice(result);
          });
  connect(chat, &SideChat::titleChanged, this, [this, session] {
    if (session == activeSession())
      emit sideChatsChanged();
  });
  connect(chat, &SideChat::runChanged, this,
          [this, session, chat, busy = false]() mutable {
            const bool working = chat->running() || chat->reviewPending();
            if (working != busy) {
              busy = working;
              emit workspaceChanged();
            }
            if (session == activeSession())
              emit sideChatsChanged();
          });
  connect(chat, &SideChat::finished, this, [this, projectId] {
    scheduleMemory();
    if (projectId == ActiveId)
      refreshFiles();
  });
}
bool HarnessController::loadSideChats(const Project &project,
                                      const SessionKey &session,
                                      QString &error) {
  const auto path = QDir(ProjectStore::sessionDirectory(project, session.Id))
                        .filePath("side-chats.json");
  if (!QFileInfo::exists(path))
    return true;
  QJsonObject index;
  if (!ProjectStore::readJson(path, index, error))
    return false;
  if (index["version"].toInt() != 1 || !index["sessions"].isArray() ||
      !index["active"].isString()) {
    error = "Invalid side conversation index.";
    return false;
  }
  QStringList ids;
  std::vector<std::unique_ptr<SideChat>> prepared;
  for (const auto &value : index["sessions"].toArray()) {
    const auto id = value.toString();
    if (id.isEmpty() || ProjectStore::sessionDirectory(project, id).isEmpty() ||
        ids.contains(id) || SessionIndexes.value(project.Id).Ids.contains(id) ||
        SideChats.contains(project.Id + '/' + id)) {
      error = "Invalid or repeated side conversation ID.";
      return false;
    }
    auto chat = std::make_unique<SideChat>(project, id);
    if (!chat->load(error))
      return false;
    ids.append(id);
    prepared.push_back(std::move(chat));
  }
  const auto active = index["active"].toString();
  if ((!ids.isEmpty() && !ids.contains(active)) ||
      (ids.isEmpty() && !active.isEmpty())) {
    error = "Active side conversation is missing.";
    return false;
  }
  for (auto &entry : prepared) {
    auto *chat = entry.release();
    chat->setParent(this);
    SideChats.insert(project.Id + '/' + chat->id(), chat);
    connectSideChat(chat, session);
  }
  SideChatIds.insert(session, ids);
  ActiveSideIds.insert(session, active);
  return true;
}
bool HarnessController::saveSideIndex(const Project &project, QString &error) {
  return ProjectStore::writeJson(
      QDir(ProjectStore::sessionDirectory(project, activeSession().Id))
          .filePath("side-chats.json"),
      {{"version", 1},
       {"sessions",
        QJsonArray::fromStringList(SideChatIds.value(activeSession()))},
       {"active", ActiveSideIds.value(activeSession())}},
      error);
}
bool HarnessController::createSideChat() {
  const auto *project = findProject(ActiveId);
  if (!project)
    return false;
  const auto id = QUuid::createUuid().toString(QUuid::WithoutBraces);
  auto chat = std::make_unique<SideChat>(*project, id);
  QString error;
  if (!chat->load(error)) {
    emit operationError(error);
    return false;
  }
  const auto sourceMessages = activeConversation()["messages"].toArray();
  const auto *runtime = Runtimes.value(activeSession());
  const bool inFlight = runtime && runtime->running();
  QString visibleAnswer;
  for (const auto &value : sourceMessages)
    if (value.toObject()["role"] == "assistant" &&
        value.toObject()["status"] == "running")
      visibleAnswer = value.toObject()["text"].toString();
  auto context = inFlight ? runtime->forkContext(visibleAnswer) : QJsonObject{};
  if (context.isEmpty()) {
    if (!ProjectStore::readJson(
            QDir(ProjectStore::sessionDirectory(*project, activeSession().Id))
                .filePath("router/context.json"),
            context, error, true)) {
      emit operationError(error);
      return false;
    }
    // A just-started runtime has not loaded its context yet. Preserve its
    // current question as well as already persisted turns. Old transcript-only
    // projects can also seed a branch without losing their visible history.
    if (inFlight || context.isEmpty()) {
      qsizetype first = 0;
      if (inFlight)
        for (qsizetype i = 0; i < sourceMessages.size(); ++i)
          if (sourceMessages[i].toObject()["role"] == "user")
            first = i;
      QString history;
      for (qsizetype i = first; i < sourceMessages.size(); ++i) {
        const auto message = sourceMessages[i].toObject();
        if (!message["text"].toString().isEmpty())
          history += message["role"].toString() + ": " +
                     message["text"].toString() + '\n';
      }
      if (!history.isEmpty()) {
        if (context.isEmpty())
          context = {{"version", 2},
                     {"profile", Profile.identity()},
                     {"checkpoint", ""},
                     {"usage", ContextUsage{}.toJson(Profile)},
                     {"groups", QJsonArray{}}};
        auto groups = context["groups"].toArray();
        const QString prompt = "Main conversation history at the fork point";
        groups.append(QJsonObject{
            {"prompt", prompt},
            {"answer", history},
            {"items",
             QJsonArray{ProviderCodec::message("user", prompt),
                        ProviderCodec::message("assistant", history)}}});
        context["groups"] = groups;
      }
    }
  }
  // A fork inherits the conversation, not the parent's in-flight updates
  // or the obligation to reconcile its separate research-plan.json.
  context.remove("activePlan");
  context.remove("investigationNotes");
  auto groups = context.value("groups").toArray();
  for (qsizetype i = 0; i < groups.size(); ++i) {
    auto group = groups.at(i).toObject();
    if (!group.contains("pendingEffect"))
      continue;
    group.remove("pendingEffect");
    group["items"] = QJsonArray{
        ProviderCodec::message("user", group["prompt"].toString()),
        ProviderCodec::message("assistant", group["answer"].toString())};
    groups[i] = group;
    context["groups"] = groups;
  }
  if (!chat->inherit(activeConversation(), context, error)) {
    emit operationError(error);
    return false;
  }
  const auto previous = ActiveSideIds.value(activeSession());
  SideChatIds[activeSession()].append(id);
  ActiveSideIds[activeSession()] = id;
  if (!saveSideIndex(*project, error)) {
    SideChatIds[activeSession()].removeLast();
    ActiveSideIds[activeSession()] = previous;
    emit operationError(error);
    return false;
  }
  auto *created = chat.release();
  created->setParent(this);
  SideChats.insert(ActiveId + '/' + id, created);
  connectSideChat(created, activeSession());
  emit sideChatsChanged();
  emit sideChatChanged();
  return true;
}
bool HarnessController::selectSideChat(const QString &id) {
  if (!SideChatIds.value(activeSession()).contains(id))
    return false;
  const auto previous = ActiveSideIds.value(activeSession());
  ActiveSideIds[activeSession()] = id;
  QString error;
  if (!saveSideIndex(*findProject(ActiveId), error)) {
    ActiveSideIds[activeSession()] = previous;
    emit operationError(error);
    return false;
  }
  emit sideChatChanged();
  return true;
}
bool HarnessController::sendSideRequest() { return submitSideRequest("queue"); }
bool HarnessController::submitSideRequest(const QString &mode) {
  const auto *project = findProject(ActiveId);
  auto *chat = sideChat();
  if (!project || !chat)
    return false;
  if (WritingProjects.contains(ActiveId)) {
    emit operationError(
        tr("Saving NeverD changes. Send after the save finishes."));
    return false;
  }
  chat->WorkerPath = resolveWorker();
  chat->UseMemory = UseMemory;
  chat->GenerateMemory = GenerateMemory;
  QString error, key;
  if (!Profile.validate(error) || !readModelKey(key, error)) {
    emit operationError(error);
    return false;
  }
  chat->updateProject(*project);
  foregroundStarted();
  if (!chat->send(Profile, std::move(key), resolveMcp(),
                  sharedMemoryFor(*project), error, mode)) {
    if (!error.isEmpty())
      emit operationError(error);
    return false;
  }
  if (mode == "queue" && !chat->pendingInputs().isEmpty())
    chat->chatRuntime()->discardCompaction();
  return true;
}
void HarnessController::quoteSideAnswer(const QString &messageId) {
  const auto *chat = sideChat();
  if (!chat)
    return;
  auto text = chat->answer(messageId);
  if (text.isEmpty())
    return;
  text.replace('\n', "\n> ");
  text = tr("Quoted from side chat '%1':\n\n> %2").arg(chat->title(), text);
  setDraft(draft().isEmpty() ? text : draft() + "\n\n" + text);
  closePreview();
  emit notice(tr("Quoted in the main conversation draft."));
}
} // namespace neverd::harness
