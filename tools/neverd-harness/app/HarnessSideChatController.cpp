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
#include "Config.h"
#include "ConversationTitle.h"
#include "HarnessController.h"
#include "ReplyVersions.h"

#include <QCryptographicHash>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonDocument>
#include <QList>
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
    result.append(
        QVariantMap{{"id", id},
                    {"title", chat->title()},
                    {"running", chat->running() || chat->hasExperts()}});
  }
  return result;
}
void HarnessController::connectSideChat(SideChat *chat,
                                        const SessionKey &session) {
  const auto &projectId = session.ProjectId;
  chat->ToolHome = DataDirectory;
  chat->ImportObject = objectImportFor(session, chat->id());
  chat->ForkThread = threadForkFor(session, chat->id());
  chat->AutomaticTitles = AutomaticTitles;
  connect(
      chat, &SideChat::memorySource, this,
      [this, projectId](const QJsonObject &source, const QJsonObject &reads) {
        queueMemory(projectId, source, reads);
      });
  connect(chat->chatRuntime(), &ResearchRuntime::expertFinished, chat,
          [this, projectId] {
            if (projectId == ActiveId)
              refreshFiles();
          });
  connect(chat, &SideChat::artifactsChanged, this,
          &HarnessController::reviewChanged);
  connect(chat, &SideChat::nextInputRequested, this, [this, chat, projectId] {
    if (WritingProjects.contains(projectId)) {
      chat->cancel();
      return;
    }
    chat->WorkerPath = resolveWorker();
    chat->Access = Access;
    chat->UseMemory = UseMemory;
    chat->GenerateMemory = GenerateMemory;
    if (chat->pendingInputs().isEmpty() || chat->running() ||
        chat->queuePaused())
      return;
    QString error, key;
    const auto *project = findProject(projectId);
    chat->Instructions = resolvedPrompt(*project);
    foregroundStarted();
    const auto profile = effectiveModel({projectId, chat->id()});
    if (!profile.validate(error) || !readModelKey(key, error) ||
        !chat->startNext(profile, std::move(key), resolveMcp(),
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
            const bool working =
                chat->running() || chat->hasExperts() || chat->reviewPending();
            if (working != busy) {
              busy = working;
              emit workspaceChanged();
            }
            if (session == activeSession())
              emit sideChatsChanged();
          });
  connect(chat, &SideChat::previewDue, this, [this, chat](const QString &run) {
    if (chat == sideChat())
      manageCompaction(true, run, "prepare");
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
    error = tr("Invalid side conversation index.");
    return false;
  }
  QStringList ids;
  std::vector<std::unique_ptr<SideChat>> prepared;
  for (const auto &value : index["sessions"].toArray()) {
    const auto id = value.toString();
    if (id.isEmpty() || ProjectStore::sessionDirectory(project, id).isEmpty() ||
        ids.contains(id) || SessionIndexes.value(project.Id).Ids.contains(id) ||
        SideChats.contains(project.Id + '/' + id)) {
      error = tr("Invalid or repeated side conversation ID.");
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
    error = tr("Active side conversation is missing.");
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
namespace {
QJsonObject branchMessage(const QJsonObject &m) {
  // Do not inherit attachments, evidence links as capabilities, charges,
  // pending inputs, tool items or a handle to the original run.
  return QJsonObject{{"id", m["id"]},
                     {"role", m["role"]},
                     {"text", m["text"]},
                     {"status", m["status"]},
                     {"edited", m["edited"].toBool()},
                     {"createdAt", m["createdAt"]},
                     {"objectId", ""}};
}

enum class HistoryScope { NewThread, SameChat };

// Unlike an ordinary side branch, an independent thread ends at a completed
// answer. An unfinished, failed or partial turn's question must not turn into
// a fresh instruction on the new thread. Keep steering messages with the turn.
QVariantMap threadPrefix(const QString &project, const QString &session,
                         const QJsonArray &source, const QString &through,
                         QJsonArray &kept,
                         HistoryScope scope = HistoryScope::NewThread) {
  QJsonArray questions;
  const auto appendQuestion = [&](const QJsonObject &message) {
    if (message["status"] != "saved")
      return;
    auto question = branchMessage(message);
    // A new thread inherits only the text. Within this chat the original
    // references still belong to their question, not to the current draft.
    if (scope == HistoryScope::SameChat && !message["inherited"].toBool())
      question["text"] = messagePrompt(message);
    if (!question["text"].toString().trimmed().isEmpty())
      questions.append(question);
  };
  qsizetype end = 0;
  int turns = 0;
  bool found = false;
  for (qsizetype index = 0; index < source.size(); ++index) {
    const auto message = source.at(index).toObject();
    const bool selected = !through.isEmpty() && message["id"] == through;
    if (found) {
      if (selected)
        return {};
      continue;
    }
    if (message["role"] == "user") {
      if (selected)
        return {};
      appendQuestion(message);
      continue;
    }
    if (scope == HistoryScope::SameChat && message["role"] == "assistant") {
      // Storage appends corrections after the running answer. Restore
      // them with that answer, not as instructions for the next question.
      while (index + 1 < source.size() &&
             source.at(index + 1).toObject()["inputKind"] == "steer")
        appendQuestion(source.at(++index).toObject());
    }
    if (message["role"] == "assistant" && message["status"] == "succeeded" &&
        !message["text"].toString().trimmed().isEmpty() &&
        !questions.isEmpty()) {
      for (const auto &question : std::as_const(questions))
        kept.append(question);
      kept.append(branchMessage(message));
      ++turns;
      end = index + 1;
      found = selected;
    } else if (selected) {
      return {};
    }
    questions = {};
  }
  if (scope == HistoryScope::SameChat || !turns ||
      (!through.isEmpty() && !found))
    return {};
  const auto stamp = QJsonDocument(QJsonArray{project, session, kept})
                         .toJson(QJsonDocument::Compact);
  const auto last = kept.last().toObject();
  return {{"through", last["id"].toString()},
          {"kept", kept.size()},
          {"turns", turns},
          {"omitted", source.size() - kept.size()},
          {"later", source.size() - end},
          {"excerpt", last["text"].toString().left(160)},
          {"revision",
           QString::fromLatin1(
               QCryptographicHash::hash(stamp, QCryptographicHash::Sha256)
                   .toHex())}};
}

// A version can restore a transcript much larger than router/context.json.
// Keep the transcript intact. Count backwards by complete public exchanges,
// then use the actual serialized router size, including provider framing, to
// choose the longest suffix that can be saved. Never cut a question in half.
QJsonObject replyHistory(const ModelProfile &profile, const QJsonArray &rows,
                         QString &notice) {
  QList<qsizetype> starts{rows.size()};
  qint64 remaining = kMaxStateBytes;
  for (auto i = rows.size(); i > 0;) {
    const auto row = rows.at(--i).toObject();
    // Each character requires at least one byte, even before JSON escaping.
    remaining -= row["text"].toString().size();
    if (remaining < 0)
      break;
    if (i == 0 || rows.at(i - 1).toObject()["role"] == "assistant")
      starts.append(i);
  }
  const auto build = [&](qsizetype count) {
    const auto first = starts.at(count);
    if (first == 0)
      return HarnessLoop::publicHistory(profile, rows);
    QJsonArray suffix;
    for (auto i = first; i < rows.size(); ++i)
      suffix.append(rows.at(i));
    return HarnessLoop::publicHistory(profile, suffix);
  };
  qsizetype kept = 0, limit = starts.size() - 1;
  auto context = build(limit);
  if (QJsonDocument(context).toJson().size() <= kMaxStateBytes) {
    kept = limit;
  } else {
    context = build(0);
    while (kept + 1 < limit) {
      const auto count = (kept + limit) / 2;
      const auto candidate = build(count);
      if (QJsonDocument(candidate).toJson().size() <= kMaxStateBytes) {
        kept = count;
        context = candidate;
      } else {
        limit = count;
      }
    }
  }
  if (starts.at(kept) != 0)
    notice = HarnessController::tr(
        "The full conversation is visible. Earlier messages no longer fit in "
        "the model context.");
  return context;
}
} // namespace

bool saveReplyRevision(const Project &project, const QString &session,
                       const ModelProfile &profile,
                       const QJsonObject &conversation, QJsonObject &usage,
                       QString &notice, QString &error) {
  const auto path = QDir(ProjectStore::sessionDirectory(project, session))
                        .filePath("router/context.json");
  QJsonObject previous;
  if (!ProjectStore::readJson(path, previous, error, true))
    return false;
  for (const auto &item : previous.value("groups").toArray()) {
    const auto group = item.toObject();
    if (group.contains("pendingReport") || group.contains("pendingEffect")) {
      error = HarnessController::tr(
          "Finish the pending action before changing answers.");
      return false;
    }
  }
  // Keep only completed public turns of the chosen continuation. In
  // particular, an HTTP diagnostic, the new running pair, stale tool calls
  // and the former continuation must not enter the next model request.
  QJsonArray publicRows;
  threadPrefix(project.Id, session, conversation.value("messages").toArray(),
               {}, publicRows, HistoryScope::SameChat);
  const auto context = replyHistory(profile, publicRows, notice);
  const bool existed = QFileInfo::exists(path);
  if (!ProjectStore::writeJson(path, context, error))
    return false;
  if (!ProjectStore::saveConversation(project, conversation, error, session)) {
    QString rollback;
    if (existed) {
      if (!ProjectStore::writeJson(path, previous, rollback))
        error += "\n" + rollback;
    } else {
      QFile file(path);
      if (!file.remove())
        error += "\n" + file.errorString();
    }
    return false;
  }
  usage = context["usage"].toObject();
  return true;
}

QJsonArray HarnessController::completedHistory(bool side) const {
  const auto *chat = side ? sideChat() : nullptr;
  QJsonArray kept;
  threadPrefix(ActiveId, chat ? chat->id() : activeSession().Id,
               chat ? chat->transcript()
                    : activeConversation()["messages"].toArray(),
               {}, kept);
  return kept;
}

bool HarnessController::copyWorkbenchChat(qsizetype row, bool rewind) {
  const auto *project = findProject(ActiveId);
  if (!WorkbenchClient || !project || sessionBusy(activeSession(), true))
    return false;
  const auto source = activeConversation()["messages"].toArray();
  const auto selected = source.at(row).toObject();
  const auto id = selected["id"].toString();
  if (id.isEmpty() || selected["inputKind"] == "steer" ||
      (rewind && (selected["role"] != "user" || selected["status"] != "saved")))
    return false;

  // Workbench copies can only start from a displayed row in the bound
  // conversation. Never accept a client-supplied seed or router checkpoint.
  // For rewind the editor restores the selected question as an unsent draft.
  QJsonArray kept;
  if (rewind) {
    QJsonArray earlier;
    for (qsizetype i = 0; i < row; ++i)
      earlier.append(source.at(i));
    threadPrefix(ActiveId, activeSession().Id, earlier, {}, kept);
  } else if (threadPrefix(ActiveId, activeSession().Id, source, id, kept)
                 .isEmpty()) {
    return false;
  }
  const auto label =
      rewind ? tr("Rewind · %1")
                   .arg(conversationTitle({{"messages", QJsonArray{selected}}}))
             : tr("Fork · %1").arg(conversationTitle({{"messages", kept}}));
  const QJsonObject seed{
      {"messages", kept},
      {"customTitle", label},
      {"branchOrigin", branchOrigin(false, rewind ? "rewind" : "thread", id)}};
  return commitNewSession(*project, seed,
                          HarnessLoop::publicHistory(Profile, kept), nullptr);
}

QVariantMap HarnessController::previewThread(const QString &id, bool side) {
  const auto *chat = side ? sideChat() : nullptr;
  if (!WorkbenchAttachment.isEmpty() || !findProject(ActiveId) ||
      (side && !chat))
    return {};
  QJsonArray kept;
  return threadPrefix(ActiveId, chat ? chat->id() : activeSession().Id,
                      chat ? chat->transcript()
                           : activeConversation()["messages"].toArray(),
                      id, kept);
}

bool HarnessController::forkThread(const QString &id, bool side,
                                   const QString &revision) {
  if (revision.isEmpty() || (side && !sideChat()))
    return false;
  const auto result = forkFrom(
      activeSession(), side ? sideChat()->id() : QString{}, {}, id, revision);
  if (!result.contains("error"))
    return true;
  emit operationError(result["error"].toString());
  return false;
}

RequestThreadFork HarnessController::threadForkFor(const SessionKey &session,
                                                   const QString &sideId) {
  return [this, session, sideId](const QString &title, const QString &through) {
    return forkFrom(session, sideId, title, through, {});
  };
}

QJsonObject HarnessController::forkFrom(const SessionKey &session,
                                        const QString &sideId,
                                        const QString &title, const QString &id,
                                        const QString &revision) {
  const bool side = !sideId.isEmpty();
  const auto *chat =
      side ? SideChats.value(session.ProjectId + '/' + sideId) : nullptr;
  if (!WorkbenchAttachment.isEmpty() || !Conversations.contains(session) ||
      (side && (!chat || !SideChatIds.value(session).contains(sideId))))
    return {{"error", tr("This conversation is no longer available.")}};
  const auto source = chat ? chat->transcript()
                           : Conversations.value(session)["messages"].toArray();
  const auto sourceId = side ? sideId : session.Id;
  QJsonArray kept;
  const auto cut = threadPrefix(session.ProjectId, sourceId, source, id, kept);
  const bool detached = revision.isEmpty();
  if (cut.isEmpty() || (!detached && cut["revision"] != revision))
    return {
        {"error", tr("The conversation changed. Preview the branch again.")}};
  const auto through = cut["through"].toString();
  const QJsonObject origin{{"kind", "thread"},
                           {"sessionId", sourceId},
                           {"side", side},
                           {"messageId", through}};
  QJsonObject seed{{"messages", kept}, {"branchOrigin", origin}};
  const auto name = title.simplified();
  if (name.size() > kManualTitleCharacters || name.contains(QChar::Null))
    return {{"error", tr("Enter a conversation title of up to %1 characters.")
                          .arg(kManualTitleCharacters)}};
  seed["customTitle"] =
      name.isEmpty() ? tr("Fork · %1").arg(conversationTitle(seed)) : name;
  QString created;
  if (!createSessionWithHistory(session.ProjectId, seed,
                                HarnessLoop::publicHistory(Profile, kept),
                                detached ? &created : nullptr))
    return {{"error", "Could not save the independent thread."}};
  return {{"thread_id", detached ? created : activeSession().Id},
          {"source_thread_id", sourceId},
          {"through_message_id", through},
          {"turns", cut["turns"].toInt()},
          {"started", false}};
}

QVariantMap HarnessController::branchHistory(const QString &id, bool side,
                                             QJsonArray &kept) const {
  const auto *chat = side ? sideChat() : nullptr;
  if (!findProject(ActiveId) || (side && !chat))
    return {};
  const auto source =
      chat ? chat->transcript() : activeConversation()["messages"].toArray();
  // An empty selector means the last committed pre-compaction boundary.
  // Older sessions without that marker still support explicit message IDs.
  QString before;
  if (id.isEmpty()) {
    before = (chat ? chat->contextUsage() : contextUsage())
                 .value("beforeTurnId")
                 .toString();
    if (before.isEmpty())
      return {};
  }
  QString through;
  bool canRewind = false;
  bool inheritedQuestion = false;
  qsizetype end = 0;
  for (const auto &entry : source) {
    const auto m = entry.toObject();
    const bool selected =
        id.isEmpty() ? m["id"] == before ||
                           (m["role"] == "assistant" && m["runId"] == before)
                     : m["id"] == id;
    if (!through.isEmpty()) {
      if (selected)
        return {}; // Ambiguous saved identity.
      continue;
    }
    ++end;
    const bool user = m["role"] == "user";
    // A repair copy stores just the committed public prefix, with no run
    // handle. A live fork's snapshot still belongs to its running turn.
    // Keep the former with its adjacent question, never as a cut itself.
    const bool repairPrefix = inheritedQuestion && !selected &&
                              m["status"] == "snapshot" &&
                              m["inherited"].toBool() && !m.contains("runId") &&
                              !m["edited"].toBool() && m["objectId"] == "";
    const bool publicText =
        user ? m["status"] == "saved"
             : m["role"] == "assistant" &&
                   (m["status"] == "succeeded" || m["status"] == "partial" ||
                    repairPrefix) &&
                   !kept.isEmpty() && kept.last().toObject()["role"] == "user";
    inheritedQuestion = false;
    if (!publicText || m["text"].toString().trimmed().isEmpty()) {
      if (selected)
        return {};
      continue;
    }
    kept.append(branchMessage(m));
    inheritedQuestion = side && user && m["inherited"].toBool();
    if (selected) {
      through = m["id"].toString();
      canRewind = user && !id.isEmpty() && !m["inherited"].toBool() &&
                  m["goalId"].toString().isEmpty();
    }
  }
  if (through.isEmpty())
    return {};
  const auto stamp =
      QJsonDocument(QJsonArray{ActiveId, chat ? chat->id() : activeSession().Id,
                               source.size(), kept})
          .toJson(QJsonDocument::Compact);
  return {{"revision",
           QString::fromLatin1(
               QCryptographicHash::hash(stamp, QCryptographicHash::Sha256)
                   .toHex())},
          {"canRewind", canRewind},
          {"through", through},
          {"kept", kept.size()},
          {"summarized", 0},
          {"omitted", source.size() - kept.size()},
          {"later", source.size() - end},
          {"excerpt", kept.last().toObject()["text"].toString().left(160)}};
}

QVariantMap HarnessController::previewPublicDraft(bool side) {
  const auto *chat = side ? sideChat() : nullptr;
  if (!findProject(ActiveId) || (side && !chat) ||
      !WorkbenchAttachment.isEmpty() || reviewBusy() ||
      sessionBusy(activeSession(), true) ||
      !(chat ? chat->contextUsage() : contextUsage())
           .value("textOnlyHistory")
           .toBool())
    return {};
  const auto source =
      chat ? chat->transcript() : activeConversation()["messages"].toArray();
  QJsonArray choices;
  QSet<QString> seen;
  for (const auto &entry : source) {
    const auto m = entry.toObject();
    const auto id = m["id"].toString();
    auto text = m["text"].toString();
    if (id.isEmpty() || text.trimmed().isEmpty() || m["inherited"].toBool() ||
        !m["objectId"].toString().isEmpty() ||
        !m["goalId"].toString().isEmpty() ||
        !((m["role"] == "user" && m["status"] == "saved") ||
          (m["role"] == "assistant" && m["status"] == "succeeded")))
      continue;
    if (seen.contains(id))
      return {};
    seen.insert(id);
    // Never seed a command, execution record, or provider history.
    choices.append(QJsonObject{{"id", id},
                               {"role", m["role"]},
                               {"quote", "> " + text.replace("\n", "\n> ")}});
  }
  const auto stamp =
      QJsonDocument(QJsonArray{ActiveId, activeSession().Id, side,
                               chat ? chat->id() : QString{},
                               Profile.identity(), source.size(), choices})
          .toJson(QJsonDocument::Compact);
  return {{"revision",
           QString::fromLatin1(
               QCryptographicHash::hash(stamp, QCryptographicHash::Sha256)
                   .toHex())},
          {"total", source.size()},
          {"choices", choices.toVariantList()}};
}

bool HarnessController::createPublicDraft(bool side,
                                          const QVariantMap &selection) {
  // Re-read on confirmation. Only selectors cross back from the preview;
  // the client cannot inject draft text, change source or reorder history.
  const auto request = QJsonObject::fromVariantMap(selection);
  const auto ids = request["ids"].toArray();
  if (request.size() != 2 || ids.isEmpty())
    return false;
  const auto preview = previewPublicDraft(side);
  if (preview.isEmpty() ||
      request["revision"] != preview["revision"].toString())
    return false;
  QSet<QString> selected;
  for (const auto &id : ids)
    selected.insert(id.toString());
  QStringList quotes;
  for (const auto &v : preview["choices"].toList()) {
    const auto item = v.toMap();
    if (selected.contains(item["id"].toString()))
      quotes.append(item["quote"].toString());
  }
  if (quotes.size() != ids.size())
    return false;
  const QJsonObject seed{{"draft", quotes.join("\n\n")}};
  if (!side)
    return createSessionWithHistory(ActiveId, seed, {});
  if (!createBranch(*findProject(ActiveId), seed, {}, true))
    return false;
  emit sideChatOpened();
  return true;
}

QVariantMap HarnessController::previewBranch(const QString &id, bool side) {
  QJsonArray kept;
  return branchHistory(id, side, kept);
}

QJsonObject HarnessController::branchOrigin(bool side, const QString &kind,
                                            const QString &message) const {
  // Historical reference only. Reopening a branch never requires its parent.
  return {{"sessionId", side ? sideChat()->id() : activeSession().Id},
          {"side", side},
          {"kind", kind},
          {"messageId", message}};
}

bool HarnessController::prepareReplyRecovery(const QString &id, bool side,
                                             bool repair) {
  const auto *project = findProject(ActiveId);
  auto *chat = side ? sideChat() : nullptr;
  if (!project || (side && !chat) || sessionBusy(activeSession(), true) ||
      (!side && !WorkbenchAttachment.isEmpty()) ||
      !(chat ? chat->draft() : draft()).isEmpty() ||
      !(chat ? chat->draftContext() : draftContext()).isEmpty())
    return false;

  // The transcript may include a diagnostic, an uncommitted stream or a
  // local edit. Recover only the latest matching pair from the saved router.
  const auto source =
      chat ? chat->transcript() : activeConversation()["messages"].toArray();
  if (source.size() < 2 || id.isEmpty())
    return false;
  const auto reply = source.last().toObject();
  const auto user = source.at(source.size() - 2).toObject();
  const auto kind = reply["turnUsage"].toObject()["recovery"].toString();
  if (reply["id"] != id || reply["role"] != "assistant" ||
      (reply["status"] != "interrupted" && reply["status"] != "failed") ||
      (kind != "prefix" && !(repair && kind == "format")) ||
      reply["runId"].toString().isEmpty() || reply["inherited"].toBool() ||
      reply["edited"].toBool() || user["role"] != "user" ||
      user["inherited"].toBool() || user["edited"].toBool() ||
      user["status"] != "saved")
    return false;
  const auto session = chat ? chat->id() : activeSession().Id;
  const auto path = QDir(ProjectStore::sessionDirectory(*project, session))
                        .filePath("router/context.json");
  QJsonObject context;
  QString error;
  if (!ProjectStore::readJson(path, context, error)) {
    emit operationError(error);
    return false;
  }
  const auto groups = context["groups"].toArray();
  const auto tail = groups.isEmpty() ? QJsonObject{} : groups.last().toObject();
  const auto answer = tail["answer"].toString();
  const auto prefix = answer.mid(HarnessLoop::UnfinishedReply.size());
  if (!tail["plainChat"].toBool() || tail["runId"] != reply["runId"] ||
      tail["prompt"] != user["text"] || tail["requestOnly"].toBool() ||
      !answer.startsWith(HarnessLoop::UnfinishedReply) || prefix.isEmpty() ||
      !reply["text"].toString().startsWith(prefix)) {
    emit operationError(
        tr("The conversation changed. Preview the branch again."));
    return false;
  }
  if (!repair) {
    const auto instruction = tr(
        "Continue from the end of the unfinished reply without repeating it.");
    if (chat) {
      chat->setRecoveryDraft(instruction);
      if (!chat->flush(error)) {
        emit operationError(error);
        return false;
      }
      return true;
    }
    auto value = activeConversation();
    value["draft"] = instruction;
    value["recoveryDraft"] = true;
    return commitConversation(activeSession(), value);
  }
  // A repair is a new text-only branch. Never copy provider items or make
  // a new request until the user has reviewed and sent the editable draft.
  QJsonArray kept;
  if (branchHistory(user["id"].toString(), side, kept).isEmpty())
    return false;
  auto snapshot = branchMessage(reply);
  snapshot["text"] = prefix;
  snapshot["status"] = "snapshot";
  kept.append(snapshot);
  const QJsonObject seed{
      {"messages", kept},
      {"branchOrigin", branchOrigin(side, "repair", id)},
      {"recoveryDraft", true},
      {"draft", tr("Repair the unfinished reply and return the complete result "
                   "in the requested format.")}};
  if (!createBranch(*project, seed, HarnessLoop::publicHistory(Profile, kept),
                    true))
    return false;
  emit sideChatOpened();
  return true;
}

bool HarnessController::rewindSession(const QString &id, bool side,
                                      const QString &revision) {
  QJsonArray kept;
  const auto preview = branchHistory(id, side, kept);
  if (!preview.value("canRewind").toBool() ||
      preview.value("revision").toString() != revision) {
    emit operationError(
        tr("The conversation changed. Preview the branch again."));
    return false;
  }
  if (sessionBusy(activeSession()) ||
      (!side && !WorkbenchAttachment.isEmpty())) {
    emit operationError(
        tr("Rewind requires an idle, standalone conversation."));
    return false;
  }
  // Build from the public prefix, not the live router checkpoint: the
  // latter may already summarize turns *after* this question.
  const auto question = kept.takeAt(kept.size() - 1).toObject();
  const QJsonObject seed{
      {"messages", kept},
      {"branchOrigin", branchOrigin(side, "rewind", id)},
      {"draft", question["text"]},
      {"customTitle",
       tr("Rewind · %1")
           .arg(conversationTitle({{"messages", QJsonArray{question}}}))}};
  const auto context = HarnessLoop::publicHistory(Profile, kept);
  if (!side)
    return createSessionWithHistory(ActiveId, seed, context);
  if (!createBranch(*findProject(ActiveId), seed, context, true))
    return false;
  emit sideChatOpened();
  return true;
}

bool HarnessController::branchFromMessage(const QString &id, bool side,
                                          const QString &revision) {
  QJsonArray kept;
  const auto preview = branchHistory(id, side, kept);
  if (revision.isEmpty() || preview.value("revision").toString() != revision) {
    emit operationError(
        tr("The conversation changed. Preview the branch again."));
    return false;
  }
  const auto origin =
      branchOrigin(side, "branch", preview["through"].toString());
  if (!createBranch(*findProject(ActiveId),
                    {{"messages", kept}, {"branchOrigin", origin}},
                    HarnessLoop::publicHistory(Profile, kept)))
    return false;
  emit sideChatOpened();
  return true;
}

bool HarnessController::createSideChat() {
  const auto *project = findProject(ActiveId);
  if (!project)
    return false;
  QString error;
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
  context.remove("importFacts");
  context.remove("investigationNotes");
  auto groups = context.value("groups").toArray();
  for (qsizetype i = 0; i < groups.size(); ++i) {
    auto group = groups.at(i).toObject();
    // Forked history is readable, but protection belongs to its owner.
    if (group.contains("protectedRange")) {
      group.remove("protectedRange");
      groups[i] = group;
    }
    if (!group.contains("pendingEffect"))
      continue;
    group.remove("pendingEffect");
    group["items"] = QJsonArray{
        ProviderCodec::message("user", group["prompt"].toString()),
        ProviderCodec::message("assistant", group["answer"].toString())};
    groups[i] = group;
  }
  if (!groups.isEmpty())
    context["groups"] = groups;
  auto seed = activeConversation();
  const auto marker = sourceMessages.isEmpty()
                          ? QString{}
                          : sourceMessages.last().toObject()["id"].toString();
  seed["branchOrigin"] = branchOrigin(false, "fork", marker);
  return createBranch(*project, seed, context);
}
bool HarnessController::createBranch(const Project &project,
                                     const QJsonObject &conversation,
                                     const QJsonObject &context, bool rewind) {
  const auto id = QUuid::createUuid().toString(QUuid::WithoutBraces);
  auto chat = std::make_unique<SideChat>(project, id);
  QString error;
  if (!chat->load(error) ||
      !chat->inherit(conversation, context, error, rewind)) {
    emit operationError(error);
    return false;
  }
  const auto previous = ActiveSideIds.value(activeSession());
  SideChatIds[activeSession()].append(id);
  ActiveSideIds[activeSession()] = id;
  if (!saveSideIndex(project, error)) {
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
  return startSideRequest(mode, nullptr);
}
bool HarnessController::startSideRequest(const QString &mode,
                                         const ReplyRevision *revision) {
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
  chat->Access = Access;
  chat->Instructions = resolvedPrompt(*project);
  chat->UseMemory = UseMemory;
  chat->GenerateMemory = GenerateMemory;
  QString error, key;
  const auto profile = chatModel(true);
  if (!profile.validate(error) || !readModelKey(key, error)) {
    emit operationError(error);
    return false;
  }
  chat->updateProject(*project);
  foregroundStarted();
  const bool sent = !revision
                        ? chat->send(profile, std::move(key), resolveMcp(),
                                     sharedMemoryFor(*project), error, mode)
                        : chat->startNext(profile, std::move(key), resolveMcp(),
                                          {}, error, revision);
  if (!sent) {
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
  // Unlike keystrokes, this edit originates outside the main composer.
  // Publish it before the caller can switch back and save a stale draft.
  emit conversationChanged();
  closePreview();
  emit notice(tr("Quoted in the main conversation draft."));
}
} // namespace neverd::harness
