//===- HarnessWorkbenchController.cpp - Bind an existing GUI session
//--------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//

#include "HarnessWorkbenchController.h"

#include "ConversationTitle.h"
#include "HarnessController.h"
#include "project/ConversationInput.h"
#include "project/EvidenceStore.h"
#include "runtime/ExecutionTrace.h"
#include "runtime/SessionUsage.h"
#include "runtime/WorkbenchLink.h"

#include <QCoreApplication>
#include <QCryptographicHash>
#include <QDir>
#include <QFileInfo>
#include <QJsonDocument>
#include <QLockFile>
#include <algorithm>
#include <utility>

namespace neverd::harness {
namespace {
// A complete inventory can be read without decoding the transport JSON.
// Names remain inert plain text; there is no navigation target in a list.
QString documentInventory(const QJsonObject &page, const QString &fallback) {
  const auto columns = page["columns"].toArray();
  const auto rows = page["rows"].toArray();
  if (columns.size() < 2 || columns[0] != "id" || columns[1] != "name" ||
      rows.isEmpty())
    return fallback;
  QStringList lines;
  for (const auto &value : rows) {
    const auto row = value.toArray();
    if (row.size() != columns.size() || row[0].toInteger(-1) < 0 ||
        !row[1].isString())
      return fallback;
    lines << QString::number(row[0].toInteger()) + QStringLiteral("  ·  ") +
                 row[1].toString().simplified();
  }
  return lines.join(u'\n');
}

bool recoverWorkbenchInputs(QJsonObject &conversation, QString &error) {
  // Inputs left by an interrupted workbench run stay in the transcript.
  // They do not become part of the next request.
  auto messages = conversation["messages"].toArray();
  for (const auto &entry : conversation["pendingInputs"].toArray()) {
    const auto input = ConversationInput::fromJson(entry.toObject(), error);
    if (!input)
      return false;
    messages.append(input->message("interrupted"));
  }
  conversation["messages"] = messages;
  conversation["pendingInputs"] = QJsonArray{};
  conversation["context"] = QJsonArray{};
  conversation["queuePaused"] = false;
  return true;
}
} // namespace

std::optional<WorkbenchConversation>
WorkbenchConversation::open(const QString &dataDirectory,
                            const QJsonObject &binding, QString &error) {
  const auto inputPath = binding.value("input_path").toString();
  const auto database = binding.value("project_path").toString();
  if (!binding.value("loaded").toBool() || inputPath.isEmpty() ||
      binding.value("project_id").toString().isEmpty() ||
      binding.value("epoch").toString().isEmpty()) {
    error =
        HarnessController::tr("The workbench analysis session is unavailable.");
    return std::nullopt;
  }
  auto input =
      ProjectStore::fingerprint(inputPath, binding.contains("document"));
  if (!input.Error.isEmpty()) {
    error = input.Error;
    return std::nullopt;
  }
  if (binding.contains("document") &&
      (binding.value("sha256").toString() != input.Sha256 ||
       binding.value("document").toString().isEmpty() ||
       binding.value("document").toString() != input.ScriptLanguage)) {
    error =
        HarnessController::tr("The workbench analysis session is unavailable.");
    return std::nullopt;
  }
  const QFileInfo identity(database.isEmpty() ? inputPath : database);
  const auto key =
      QCryptographicHash::hash(identity.absoluteFilePath().toUtf8() + '\0' +
                                   input.Sha256.toLatin1(),
                               QCryptographicHash::Sha256)
          .toHex();
  WorkbenchConversation chat;
  chat.Directory =
      QDir(dataDirectory).filePath("workbench/" + QString::fromLatin1(key));
  chat.Name = identity.fileName();
  chat.Input = std::move(input);
  const QDir directory(ProjectStore::stateDirectory(chat.Directory));
  if (!QFileInfo::exists(directory.filePath("project.json")))
    return chat;
  chat.Snapshot = ProjectStore::open(chat.Directory, error);
  QJsonObject conversation;
  if (!chat.Snapshot ||
      !SessionIndex::load(*chat.Snapshot, chat.Index, error) ||
      !ProjectStore::readConversation(*chat.Snapshot, conversation, error,
                                      chat.Index.Active) ||
      !recoverWorkbenchInputs(conversation, error))
    return std::nullopt;
  chat.Title = conversationTitle(conversation);
  chat.SavedDraft = conversation.value("stashedDraft").toObject();
  chat.Messages = conversation.value("messages").toArray();
  for (qsizetype i = 0; i < chat.Messages.size(); ++i) {
    auto message = chat.Messages.at(i).toObject();
    if (message.value("status") == "running") {
      message["status"] = "snapshot";
      chat.Messages[i] = message;
    }
  }
  return chat;
}

QVariantList WorkbenchConversation::execution(const QString &runId,
                                              QString &error) const {
  return Snapshot ? ExecutionTrace::read(*Snapshot, runId, error)
                  : QVariantList{};
}

QJsonObject
HarnessController::workbenchEvidence(const WorkbenchConversation *preview,
                                     const QString &id,
                                     bool includePage) const {
  // Saved chats can be inspected without opening a writer, reading model
  // settings or attaching a worker. Do not change the desktop inspector.
  const bool connected = WorkbenchClient && !ActiveId.isEmpty();
  const Project *project = nullptr;
  if (connected)
    project = findProject(ActiveId);
  else if (preview && preview->Snapshot)
    project = &*preview->Snapshot;
  if (!project)
    return {{"error", historicalEvidence()}};

  QJsonObject record;
  QString error;
  if (!EvidenceStore::read(*project, id, record, error))
    return {{"error", error}};

  // Scope both previews and jumps to the displayed chat. A Markdown
  // link is not permission to read a different run or navigate from it.
  const auto messages = connected ? activeConversation()["messages"].toArray()
                                  : preview->Messages;
  const auto run = record["runId"].toString();
  if (run.isEmpty() || std::none_of(messages.cbegin(), messages.cend(),
                                    [&run](const QJsonValue &value) {
                                      return value.toObject()["runId"] == run;
                                    }))
    return {{"error", tr("This conversation is no longer available.")}};

  // Never forward the descriptor, arguments or provider metadata. Every
  // explicit open reads the record again; a preview is not a jump token.
  QJsonObject result;
  const bool document = record["tool"] == "read_script_code";
  const bool inventory = record["tool"] == "list_script_code";
  auto text = record["text"].toString();
  const auto end = text.indexOf('\n');
  QJsonObject header;
  if (text.startsWith('{') && (end > 0 || document || inventory))
    header = QJsonDocument::fromJson(text.left(end).toUtf8()).object();
  if (includePage) {
    // Strip only a matching transport header. Text itself is always inert.
    if (header["revision"] == record["revision"]) {
      if (inventory && record["offset"].toInteger() == 0 &&
          record["nextOffset"].toInteger(-1) < 0)
        text = documentInventory(header, text);
      else if (document && header.contains("function") &&
               header.contains("language")) {
        if (end > 0)
          text.remove(0, end + 1);
        else if (header["text"].isString())
          text = header["text"].toString();
      } else if (end > 0 && (header.contains("representation") ||
                             header.contains("address"))) {
        text.remove(0, end + 1);
      }
    }
    result.insert("text", text);
    result.insert("tool", record["tool"]);
    result.insert("hasMore", record["nextOffset"].toInteger(-1) >= 0);
  }
  const auto *runtime = Runtimes.value(activeSession());
  if (runtime && !WorkbenchAttachment.isEmpty() &&
      runtime->ownsAttachedSession(record["objectId"].toString(),
                                   record["analysisSession"].toString())) {
    if (document) {
      const auto position = workbench::attachedDocument(record, header);
      if (!position.isEmpty()) {
        result.insert("documentLocation", position);
        if (includePage) {
          const auto name = header["name"].toString().simplified();
          const auto member = header["component_name"].toString().simplified();
          QString label =
              name.isEmpty() ? record["objectName"].toString() : name;
          if (!member.isEmpty() && member != label)
            label = member + QStringLiteral(" · ") + label;
          result.insert("documentLabel", label);
          if (header["language"] == "web") {
            result.insert("documentDialect", header["dialect"].toString());
            if (header["original_line"].toInt() > 0)
              result.insert("originalLine", header["original_line"]);
          }
        }
        result.insert("revision", record["revision"]);
        return result;
      }
    }
    if (const auto location = workbench::attachedLocation(record);
        !location.isEmpty()) {
      result.insert("address", location["address"]);
      result.insert("revision", location["revision"]);
      return result;
    }
  }
  QString reason;
  if (record["tool"] == "list_script_code")
    reason = tr("Read a function to open its code.");
  else if (document || !record["address"].toString().isEmpty())
    reason = historicalEvidence();
  else
    reason = QCoreApplication::translate(
        "neverd::harness::HarnessWorkbench",
        "This evidence does not have a code address.");
  result.insert(includePage ? "hint" : "error", reason);
  return result;
}

bool HarnessController::reloadWorkbenchModel(QString &error) {
  QJsonObject config;
  const auto model = readConfiguredModel(config, error);
  if (!model)
    return false;
  if (model->Model.isEmpty()) {
    error = tr("Configure a model in the standalone NeverD Harness first.");
    return false;
  }
  if (!model->validate(error))
    return false;
  // Refresh only the model after editing it in the standalone dialog. The
  // attachment, project lock and authorized tools belong to this session.
  Profile = *model;
  WorkbenchEffort.reset();
  reloadCredential();
  return true;
}

bool HarnessController::submitWorkbenchInput(const QString &text,
                                             const QString &selection,
                                             const QString &title,
                                             const QString &mode) {
  const auto *project = findProject(ActiveId);
  if (!WorkbenchClient || !project || project->Objects.isEmpty() ||
      text.trimmed().isEmpty())
    return false;
  // Workbench drafts live in the editor. Capture this selection with this
  // turn, not via a second autosave that could leak it into a later draft.
  QJsonArray context;
  if (!selection.isEmpty()) {
    const QJsonObject item{
        {"kind", "selection"}, {"title", title}, {"text", selection}};
    QString error;
    if (!EvidenceStore::validateReference(item, error)) {
      emit operationError(error);
      return false;
    }
    context.append(item);
  }
  return submitCapturedInput(
      ConversationInput::capture(text, project->Objects.front().Id, context),
      mode);
}

bool HarnessController::initializeWorkbench(
    const WorkbenchConversation &conversation, const QString &attachment,
    QString &error) {
  if (!QFileInfo(attachment).isFile()) {
    error = tr("The workbench analysis session is unavailable.");
    return false;
  }
  QJsonObject config;
  if (!loadConfiguration(config, error))
    return false;
  if (!modelConfigured()) {
    error = tr("Configure a model in the standalone NeverD Harness first.");
    return false;
  }
  if (!Profile.validate(error))
    return false;
  WorkbenchAttachment = attachment;
  Sharing = false;
  WorkbenchEffort.reset();
  if (!openWorkbenchChats(conversation, error))
    return false;
  reloadCredential();
  return true;
}

bool HarnessController::openWorkbenchChats(
    const WorkbenchConversation &conversation, QString &error) {
  // Binding for the first local write must not consult, overwrite or
  // start a background request with the user's standalone profile.
  if (WorkbenchClient && !ActiveId.isEmpty())
    return true;
  WorkbenchClient = true;
  if (WorkbenchAttachment.isEmpty())
    GenerateMemory = false;
  const auto &directory = conversation.Directory;
  if (!QDir().mkpath(directory)) {
    error = tr("Cannot create the workbench conversation directory.");
    return false;
  }
  // Serialize first-time creation; bindProject then holds the ordinary editor
  // lock for this workspace for the lifetime of the attached client.
  QLockFile creation(QDir(directory).filePath("create.lock"));
  if (!creation.tryLock()) {
    error = tr("Another Harness is opening this workbench conversation.");
    return false;
  }
  auto project =
      QFileInfo::exists(ProjectStore::stateDirectory(directory))
          ? ProjectStore::open(directory, error)
          : ProjectStore::create(directory, conversation.Name, error);
  if (!project || !bindProject(*project, error))
    return false;
  auto *bound = findProject(project->Id);
  if (bound->Objects.isEmpty()) {
    if (!ProjectStore::addObject(*bound, conversation.Input, error))
      return false;
  } else if (!ProjectStore::relocateObject(*bound, bound->Objects.front().Id,
                                           conversation.Input, error)) {
    return false;
  }
  if (!readWorkbenchPrompts(*bound, WorkbenchPrompts, error))
    return false;
  // A read-only preview doesn't hold the editor lock. Don't redirect a
  // pending action if another client switched conversations in the meantime.
  if (SessionIndexes.value(bound->Id).Active != conversation.Index.Active ||
      !selectProject(bound->Id)) {
    error = tr("Cannot open the workbench conversation.");
    return false;
  }
  return activateWorkbenchChat(error);
}

QJsonObject
HarnessController::workbenchDraft(const WorkbenchConversation *preview) const {
  return ActiveId.isEmpty()
             ? preview->SavedDraft
             : activeConversation().value("stashedDraft").toObject();
}

bool HarnessController::storeWorkbenchDraft(const QString &text, int cursor) {
  // The workbench never autosaves the editor or its current selection. Use
  // the same saved slot as standalone, but stage a text-only copy without
  // touching any unsent input, recovery flags or session attachments.
  auto conversation = activeConversation();
  if (text.isEmpty()) {
    conversation.remove("stashedDraft");
  } else {
    QJsonObject editor{{"draft", text}};
    if (!exchangeDraft(editor, cursor))
      return false;
    conversation["stashedDraft"] = editor.value("stashedDraft");
  }
  return commitConversation(activeSession(), conversation);
}

bool HarnessController::activateWorkbenchChat(QString &error) {
  const auto *bound = findProject(ActiveId);
  if (!WorkbenchClient || !bound || bound->Objects.isEmpty()) {
    error = tr("Cannot open the workbench conversation.");
    return false;
  }
  selectObject(bound->Objects.front().Id);
  WorkbenchEffort.reset();
  auto current = activeConversation();
  if (!recoverWorkbenchInputs(current, error))
    return false;
  if (!commitConversation(activeSession(), current)) {
    error = tr("Cannot save the workbench conversation.");
    return false;
  }
  return true;
}

bool HarnessController::deleteWorkbenchChats(const QStringList &ids,
                                             bool clear) {
  const auto *project = findProject(ActiveId);
  auto index = SessionIndexes.value(ActiveId);
  // Clear only the visible rows the user confirmed. A preview may have
  // gone stale before acquiring the editor lock. Never delete a new row.
  const QSet<QString> selected(ids.cbegin(), ids.cend());
  if (!WorkbenchClient || !project || ids.isEmpty() ||
      selected.size() != ids.size() || (!clear && ids.size() != 1) ||
      (clear && ids.size() != index.Ids.size() - index.Archived.size())) {
    emit operationError(tr("This conversation is no longer available."));
    return false;
  }
  for (const auto &id : ids) {
    if (!index.visible(id)) {
      emit operationError(tr("This conversation is no longer available."));
      return false;
    }
    if (sessionBusy({ActiveId, id})) {
      emit operationError(
          tr("Stop the analysis in this conversation or its side chat first."));
      return false;
    }
    index.Pinned.remove(id);
  }
  index.Ids.removeIf([&](const auto &id) { return selected.contains(id); });
  return commitSessionIndex(*project, std::move(index), ids);
}

QJsonObject
HarnessController::workbenchUsage(const WorkbenchConversation *preview,
                                  const QString &id, QString &error) const {
  // Read only the saved numeric counters. Opening a historical chat must
  // not start a runtime or expose checkpoint text from contextUsage().
  if (ActiveId.isEmpty() && preview && id == preview->Index.Active) {
    if (!preview->Snapshot)
      return {};
    return SessionUsage::saved(
        ProjectStore::sessionDirectory(*preview->Snapshot, id));
  }
  if (WorkbenchClient && !ActiveId.isEmpty() && id == activeSession().Id)
    if (const auto *project = findProject(ActiveId))
      return SessionUsage::saved(ProjectStore::sessionDirectory(*project, id));
  error = tr("This conversation is no longer available.");
  return {};
}

QJsonObject
HarnessController::workbenchChats(const WorkbenchConversation *preview,
                                  bool archived, QString &error) const {
  // Keep history read-only until an explicit write. The client gets names
  // and opaque session keys in this one binding, never project paths,
  // context, object lists, side chats or other transcripts. An archive
  // request is explicit and never mixed into a clear-history confirmation.
  const bool snapshot = ActiveId.isEmpty();
  const auto index = snapshot ? preview->Index : SessionIndexes.value(ActiveId);
  QJsonArray pinned, items;
  int number = 0;
  for (const auto &id : index.Ids) {
    ++number;
    if (index.Archived.contains(id) != archived)
      continue;
    QJsonObject conversation;
    if (!snapshot)
      conversation = Conversations.value({ActiveId, id});
    else if (preview->Snapshot &&
             !ProjectStore::readConversation(*preview->Snapshot, conversation,
                                             error, id))
      return {};
    const bool pin = index.Pinned.contains(id);
    (pin ? pinned : items)
        .prepend(QJsonObject{{"id", id},
                             {"title", conversationTitle(conversation)},
                             {"number", number},
                             {"pinned", pin}});
  }
  for (const auto &row : std::as_const(items))
    pinned.append(row);
  return {{"active", index.Active}, {"items", pinned}};
}
} // namespace neverd::harness
