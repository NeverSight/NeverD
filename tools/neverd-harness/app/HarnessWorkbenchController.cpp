//===- HarnessWorkbenchController.cpp - Bind an existing GUI session
//--------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//

#include "HarnessWorkbenchController.h"

#include "HarnessController.h"
#include "project/ConversationInput.h"
#include "project/EvidenceStore.h"
#include "runtime/ExecutionTrace.h"

#include <QCoreApplication>
#include <QCryptographicHash>
#include <QDir>
#include <QFileInfo>
#include <QLockFile>
#include <utility>

namespace neverd::harness {
namespace {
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
  auto input = ProjectStore::fingerprint(inputPath);
  if (!input.Error.isEmpty()) {
    error = input.Error;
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
      !ProjectStore::readConversation(*chat.Snapshot, conversation, error) ||
      !recoverWorkbenchInputs(conversation, error))
    return std::nullopt;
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

QString WorkbenchConversation::evidenceIssue(const QString &id) const {
  if (Snapshot) {
    QJsonObject record;
    QString error;
    if (!EvidenceStore::read(*Snapshot, id, record, error))
      return error;
    if (record["address"].toString().isEmpty())
      return QCoreApplication::translate(
          "neverd::harness::HarnessWorkbench",
          "This evidence does not have a code address.");
  }
  return HarnessController::historicalEvidence();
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
  WorkbenchAttachment = attachment;
  Sharing = false;
  if (!selectProject(bound->Id)) {
    error = tr("Cannot open the workbench conversation.");
    return false;
  }
  selectObject(bound->Objects.front().Id);

  auto current = activeConversation();
  if (!recoverWorkbenchInputs(current, error))
    return false;
  if (!commitConversation(activeSession(), current)) {
    error = tr("Cannot save the workbench conversation.");
    return false;
  }
  reloadCredential();
  return true;
}
} // namespace neverd::harness
