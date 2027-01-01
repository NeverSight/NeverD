//===- SideChat.cpp - Independent project side conversation --------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// Reuse the same analysis runtime and compaction with a separate session ID.
//===----------------------------------------------------------------------===//
#include "SideChat.h"

#include "Config.h"
#include "ConversationTitle.h"
#include "ReplyVersions.h"
#include "project/EvidenceStore.h"
#include "project/ImageStore.h"

#include <QDateTime>
#include <QDir>
#include <QUuid>

namespace neverd::harness {
SideChat::SideChat(Project project, QString id, QObject *parent)
    : QObject(parent), ProjectValue(std::move(project)), Id(std::move(id)),
      Title(tr("New chat")), Runtime(this) {
  StreamTimer.setSingleShot(true);
  StreamTimer.setInterval(model_limits::kStreamUiUpdateMs);
  connect(&StreamTimer, &QTimer::timeout, this, &SideChat::messagesChanged);
  SaveTimer.setSingleShot(true);
  SaveTimer.setInterval(kDraftSaveDelayMs);
  connect(&SaveTimer, &QTimer::timeout, this, [this] {
    QString error;
    if (!flush(error)) {
      Runtime.cancel();
      emit operationError(error);
    }
  });
  connect(&Runtime, &ResearchRuntime::changed, this, &SideChat::runChanged);
  connect(&Runtime, &ResearchRuntime::expertProgress, this,
          &SideChat::runChanged);
  connect(&Runtime, &ResearchRuntime::expertChanged, this,
          &SideChat::runChanged);
  connect(&Runtime, &ResearchRuntime::previewStorageError, this,
          &SideChat::operationError);
  connect(&Runtime, &ResearchRuntime::memorySource, this,
          &SideChat::memorySource);
  connect(&Runtime, &ResearchRuntime::artifactsChanged, this,
          &SideChat::artifactsChanged);
  connect(&Runtime, &ResearchRuntime::textDelta, this,
          [this](const QString &text) { updateAnswer(text, "running", true); });
  connect(&Runtime, &ResearchRuntime::steeringApplied, this,
          [this](const QString &id) {
            auto messages = Conversation["messages"].toArray();
            for (qsizetype i = 0; i < messages.size(); ++i) {
              auto message = messages[i].toObject();
              if (message["id"] == id) {
                message["status"] = "saved";
                messages[i] = message;
              }
            }
            // This is a delivery receipt, not a draft. Persist it before
            // the next request so a restart keeps the update editable.
            Conversation["messages"] = messages;
            Dirty = true;
            QString error;
            if (!flush(error)) {
              SaveTimer.start();
              emit operationError(error);
            }
            emit messagesChanged();
          });
  connect(&Runtime, &ResearchRuntime::finished, this,
          [this](QString text, const QString &error, bool cancelled) {
            if (Runtime.compactOnly()) {
              if (!cancelled && !error.isEmpty())
                emit operationError(error);
              else if (!cancelled)
                emit compacted(text);
              emit runChanged();
              emit finished();
              if (!queuePaused())
                QTimer::singleShot(0, this, &SideChat::nextInputRequested);
              return;
            }
            Runtime.finishInputs(Conversation);
            if ((cancelled || !error.isEmpty() ||
                 !Runtime.reviewError().isEmpty()) &&
                (Runtime.resultStatus() != "interrupted" ||
                 !pendingInputs().isEmpty()))
              Conversation["queuePaused"] = true;
            if (!error.isEmpty()) {
              if (text.isEmpty())
                text = answer(MessageId);
              if (!text.isEmpty())
                text += "\n\n";
              text += error;
            }
            updateAnswer(text, Runtime.resultStatus(), false,
                         Runtime.turnUsage(Conversation["messages"].toArray()));
            QString storageError;
            if (!flush(storageError)) {
              Runtime.markSavePending(Conversation);
              emit operationError(storageError);
            }
            emit messagesChanged();
            emit runChanged();
            if (storageError.isEmpty() && !cancelled && error.isEmpty() &&
                Runtime.previewDue())
              emit previewDue(Runtime.runId());
            emit finished();
            emit draftChanged();
            if (error.isEmpty() && !cancelled && !queuePaused())
              QTimer::singleShot(0, this, &SideChat::nextInputRequested);
          });
}
bool SideChat::load(QString &error) {
  if (!ProjectStore::readConversation(ProjectValue, Conversation, error, Id))
    return false;
  if (!Runtime.openConversation(ProjectValue, Id, error))
    return false;
  QString recoveryError;
  if (!ResearchRuntime::recoverChat(ProjectValue, Id, Conversation,
                                    recoveryError))
    emit operationError(recoveryError);
  const auto title = conversationTitle(Conversation);
  if (!title.isEmpty())
    Title = title;
  auto messages = Conversation["messages"].toArray();
  for (qsizetype i = 0; i < messages.size(); ++i) {
    auto message = messages[i].toObject();
    if (message["status"] == "running" || message["status"] == "pending") {
      message["status"] = "interrupted";
      messages[i] = message;
      Dirty = true;
    }
  }
  Conversation["messages"] = messages;
  if (!Conversation["pendingInputs"].toArray().isEmpty()) {
    Conversation["queuePaused"] = true;
    Dirty = true;
  }
  return flush(error);
}
bool SideChat::inherit(const QJsonObject &conversation,
                       const QJsonObject &context, QString &error,
                       bool rewind) {
  Conversation["branchOrigin"] = conversation.value("branchOrigin");
  if (rewind) {
    Conversation["draft"] = conversation["draft"];
    Conversation["recoveryDraft"] = conversation.value("recoveryDraft");
    Conversation["customTitle"] = conversation["customTitle"];
    Title = conversationTitle(Conversation);
  }
  QJsonArray messages;
  for (const auto &entry : conversation["messages"].toArray()) {
    auto message = entry.toObject();
    if (message["text"].toString().isEmpty())
      continue;
    message["inherited"] = true;
    if (message["status"] == "running")
      message["status"] = "snapshot";
    messages.append(message);
  }
  Conversation["messages"] = messages;
  Conversation["forkedAt"] =
      QDateTime::currentDateTimeUtc().toString(Qt::ISODateWithMs);
  Dirty = true;
  if (!context.isEmpty() &&
      !ProjectStore::writeJson(
          QDir(ProjectStore::sessionDirectory(ProjectValue, Id))
              .filePath("router/context.json"),
          context, error))
    return false;
  return flush(error);
}
QVariantList SideChat::messages() const {
  return visibleMessages(Conversation, TranscriptView::Side);
}
QVariantList SideChat::inheritedMessages() const {
  QVariantList result;
  for (const auto &entry : Conversation["messages"].toArray())
    if (entry.toObject()["inherited"].toBool())
      result.append(entry.toVariant());
  return result;
}
bool SideChat::flush(QString &error) {
  SaveTimer.stop();
  if (!Dirty)
    return true;
  if (!ProjectStore::saveConversation(
          ProjectValue, ResearchRuntime::autosave(Conversation, &Runtime),
          error, Id))
    return false;
  Dirty = false;
  return true;
}
void SideChat::setRecoveryDraft(const QString &text) {
  Conversation["recoveryDraft"] = true;
  setDraft(text);
}
void SideChat::setDraft(const QString &text) {
  if (draft() == text)
    return;
  Conversation["draft"] = text;
  if (text.isEmpty())
    Conversation.remove("recoveryDraft");
  Dirty = true;
  SaveTimer.start();
  emit draftChanged();
}
bool SideChat::rename(const QString &title) {
  auto updated = Conversation;
  updated["customTitle"] = title;
  QString error;
  if (!ProjectStore::saveConversation(
          ProjectValue, ResearchRuntime::autosave(updated, &Runtime), error,
          Id)) {
    emit operationError(error);
    return false;
  }
  Conversation = updated;
  Title = title;
  emit titleChanged();
  return true;
}
bool SideChat::setContext(const QJsonArray &context, QString &error) {
  auto updated = Conversation;
  updated["context"] = context;
  return commitDraft(updated, error);
}
bool SideChat::swapDraft(int cursor, QString &error) {
  auto updated = Conversation;
  return exchangeDraft(updated, cursor) && commitDraft(updated, error);
}
bool SideChat::commitDraft(const QJsonObject &updated, QString &error) {
  if (!ProjectStore::saveConversation(
          ProjectValue, ResearchRuntime::autosave(updated, &Runtime), error,
          Id))
    return false;
  Conversation = updated;
  Dirty = false;
  SaveTimer.stop();
  emit draftChanged();
  return true;
}
QVariantMap SideChat::contextUsage() const {
  if (!Runtime.runId().isEmpty())
    return Runtime.contextUsage();
  QJsonObject saved;
  QString error;
  const auto directory = ProjectStore::sessionDirectory(ProjectValue, Id);
  QVariantMap result;
  if (ProjectStore::readJson(QDir(directory).filePath("router/context.json"),
                             saved, error, true))
    result = saved["usage"].toObject().toVariantMap();
  const auto totals = ResearchRuntime::savedPreviewTotals(directory);
  const auto session = SessionUsage::saved(directory);
  if (!session.isEmpty())
    result["sessionTotals"] = session.toVariantMap();
  if (!totals.isEmpty())
    result["previewTotals"] = totals;
  return result;
}
QString SideChat::answer(const QString &messageId) const {
  for (const auto &entry : Conversation["messages"].toArray()) {
    const auto message = entry.toObject();
    if (message["id"] == messageId && message["role"] == "assistant")
      return message["text"].toString();
  }
  return {};
}
bool SideChat::compact(const ModelProfile &profile, const QString &key,
                       QString &error, const QJsonObject &selection) {
  return Runtime.compact(ProjectValue, profile, key, Id, true, error,
                         selection);
}
bool SideChat::send(const ModelProfile &profile, QString key, QString mcp,
                    QJsonArray sharedMemory, QString &error,
                    const QString &mode) {
  const auto context = Conversation["context"].toArray();
  const bool hasImages = !images::references(context).isEmpty();
  if (hasImages && mode == "steer" && running()) {
    error = tr("Queue images for the next turn.");
    return false;
  }
  if (!images::ready(ProjectValue, profile, context, error) ||
      (draft().trimmed().isEmpty() && !hasImages) ||
      (mode != "queue" && mode != "steer") ||
      (mode == "steer" && running() && !Runtime.canSteer()))
    return false;
  auto input = ConversationInput::capture(draft(), {},
                                          Conversation["context"].toArray());
  const auto previous = Conversation;
  Conversation["draft"] = "";
  Conversation["context"] = QJsonArray{};
  const bool steer = mode == "steer" && running() &&
                     !Conversation.value("recoveryDraft").toBool();
  if (steer) {
    input.appendSteer(Conversation);
  } else {
    // The first input of a repair copy follows its saved prefix. This
    // also covers copies created before the input flag existed. A fork
    // of a running reply still has a runId and is not a repair.
    const auto messages = Conversation["messages"].toArray();
    if (!messages.isEmpty() &&
        Conversation["pendingInputs"].toArray().isEmpty()) {
      const auto last = messages.last().toObject();
      input.TextRecovery =
          last["inherited"].toBool() && last["role"] == "assistant" &&
          last["status"] == "snapshot" && !last.contains("runId");
    }
    input.enqueue(Conversation);
  }
  Dirty = true;
  if (!flush(error)) {
    Conversation = previous;
    return false;
  }
  emit draftChanged();
  emit messagesChanged();
  if (running()) {
    if (!steer || Runtime.steer(input.Id, input.prompt(), error, input.Text))
      return true;
    QString rollback;
    if (commitDraft(previous, rollback))
      emit messagesChanged();
    else
      error += "\n" + rollback;
    return false;
  }
  return queuePaused() || startNext(profile, std::move(key), std::move(mcp),
                                    std::move(sharedMemory), error);
}
bool SideChat::commitRevision(const ModelProfile &profile,
                              const QJsonObject &revision, QString &error) {
  QJsonObject usage;
  QString message;
  if (!saveReplyRevision(ProjectValue, Id, profile, revision, usage, message,
                         error))
    return false;
  SaveTimer.stop();
  Dirty = false;
  Conversation = revision;
  Runtime.messageEdited(usage);
  if (!message.isEmpty())
    emit compacted(message);
  const auto title = conversationTitle(Conversation);
  if (title != Title) {
    Title = title;
    emit titleChanged();
  }
  emit messagesChanged();
  return true;
}

bool SideChat::startNext(const ModelProfile &profile, QString key, QString mcp,
                         QJsonArray sharedMemory, QString &error,
                         const ReplyRevision *revision) {
  auto next = revision ? revision->Conversation : Conversation;
  auto pending = next["pendingInputs"].toArray();
  if (running() || next["queuePaused"].toBool() || pending.isEmpty())
    return false;
  const auto input =
      ConversationInput::fromJson(pending.first().toObject(), error);
  if (!input || !images::ready(ProjectValue, profile, input->Context, error) ||
      !EvidenceStore::validateBindings(ProjectValue, input->Context, error))
    return false;
  const auto prompt = input->prompt();
  const auto previous = Conversation;
  const auto timestamp =
      QDateTime::currentDateTimeUtc().toString(Qt::ISODateWithMs);
  MessageId = QUuid::createUuid().toString(QUuid::WithoutBraces);
  auto messages = next["messages"].toArray();
  messages.append(input->message());
  const auto replyIndex = messages.size();
  messages.append(QJsonObject{{"id", MessageId},
                              {"role", "assistant"},
                              {"text", ""},
                              {"status", "running"},
                              {"objectId", ""},
                              {"createdAt", timestamp}});
  if (revision)
    revision->appendUpdates(messages);
  next["messages"] = messages;
  pending.removeFirst();
  next["pendingInputs"] = pending;
  if (!revision) {
    Conversation = next;
    Dirty = true;
    if (!flush(error)) {
      Conversation = previous;
      return false;
    }
  } else if (!commitRevision(profile, next, error))
    return false;
  const bool firstQuestion = !revision && this->messages().size() == 2;
  if (firstQuestion) {
    Title = conversationTitle(Conversation);
    emit titleChanged();
  }
  if (!revision) {
    emit draftChanged();
    emit messagesChanged();
  }
  ResearchRunOptions options;
  options.Access = input->TextRecovery ? ToolAccess::ChatOnly : Access;
  options.UserPrompt = input->Text;
  options.Images = images::references(input->Context);
  options.Instructions = Instructions;
  options.UseMemory = UseMemory;
  options.GenerateMemory = GenerateMemory;
  if (revision)
    revision->configure(options);
  options.ToolHome = ToolHome;
  options.WorkerPath = WorkerPath;
  options.ImportObject = ImportObject;
  options.ForkThread = ForkThread;
  options.SessionId = Id;
  options.SideConversation = true;
  if (!Runtime.start(ProjectValue, profile, key, std::move(mcp), prompt, {},
                     std::move(sharedMemory), error, options)) {
    updateAnswer(error, "failed", false);
    QString storageError;
    if (!flush(storageError))
      error += "\n" + storageError;
    return false;
  }
  messages = Conversation["messages"].toArray();
  auto reply = messages.at(replyIndex).toObject();
  reply["runId"] = Runtime.runId();
  messages[replyIndex] = reply;
  Conversation["messages"] = messages;
  Dirty = true;
  if (!flush(error)) {
    Runtime.cancel();
    return false;
  }
  if (AutomaticTitles && firstQuestion && !input->TextRecovery &&
      !Conversation.contains("customTitle")) {
    requestConversationTitle(
        Runtime, profile, key, input->Text, [this](const QString &title) {
          if (Conversation.contains("customTitle"))
            return;
          auto updated = Conversation;
          updated["generatedTitle"] = title;
          QString error;
          if (!ProjectStore::saveConversation(
                  ProjectValue, ResearchRuntime::autosave(updated, &Runtime),
                  error, Id)) {
            emit operationError(error);
            return;
          }
          Conversation = updated;
          Title = title;
          emit titleChanged();
        });
  }
  emit runChanged();
  return true;
}
void SideChat::cancel() {
  Conversation["queuePaused"] = true;
  Dirty = true;
  QString error;
  if (!flush(error))
    emit operationError(error);
  emit draftChanged();
  Runtime.cancel();
}
void SideChat::resumeQueue() {
  if (Conversation["pendingInputs"].toArray().isEmpty())
    return;
  const bool paused = queuePaused();
  Conversation["queuePaused"] = false;
  Dirty = true;
  QString error;
  if (!flush(error)) {
    Conversation["queuePaused"] = paused;
    emit operationError(error);
    return;
  }
  emit draftChanged();
  if (!running())
    emit nextInputRequested();
}
void SideChat::discardQueuedInput(const QString &id) {
  auto pending = Conversation["pendingInputs"].toArray();
  for (qsizetype i = 0; i < pending.size(); ++i)
    if (pending[i].toObject()["id"] == id) {
      const auto removed = pending.takeAt(i).toObject();
      Conversation["pendingInputs"] = pending;
      Dirty = true;
      QString error;
      if (!flush(error))
        emit operationError(error);
      else if (!images::references(removed["context"].toArray()).isEmpty())
        images::collectUnused(ProjectValue);
      emit draftChanged();
      return;
    }
}
void SideChat::updateAnswer(const QString &text, const QString &status,
                            bool append, const QJsonObject &turnUsage) {
  bool firstChunk = false;
  auto messages = Conversation["messages"].toArray();
  for (qsizetype i = 0; i < messages.size(); ++i) {
    auto message = messages[i].toObject();
    if (message["id"] != MessageId)
      continue;
    firstChunk =
        append && message["text"].toString().isEmpty() && !text.isEmpty();
    message["text"] = append ? message["text"].toString() + text : text;
    message["status"] = status;
    if (!turnUsage.isEmpty())
      message["turnUsage"] = turnUsage;
    messages[i] = message;
    break;
  }
  Conversation["messages"] = messages;
  Dirty = true;
  if (status == "failed" && images::restoreFailedInput(Conversation, MessageId))
    emit draftChanged();
  if (firstChunk)
    emit messagesChanged();
  else if (!StreamTimer.isActive())
    StreamTimer.start();
  if (!SaveTimer.isActive())
    SaveTimer.start(model_limits::kRunAutosaveMs);
}
} // namespace neverd::harness
