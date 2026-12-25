//===- HarnessPromptController.cpp - Scoped desktop prompts
//----------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
#include "ConversationTitle.h"
#include "HarnessController.h"
#include "HarnessWorkbenchController.h"

#include <QDir>
#include <QFileInfo>
#include <algorithm>

namespace neverd::harness {
namespace {
QJsonObject layer(const PromptInstructions &instructions) {
  return {{"text", instructions.Text}, {"replace", instructions.Replace}};
}

bool validLayer(const QJsonValue &value) {
  const auto object = value.toObject();
  return object.size() == 2 && object["text"].isString() &&
         object["replace"].isBool() &&
         (!object["replace"].toBool() ||
          !object["text"].toString().trimmed().isEmpty());
}

PromptInstructions readLayer(const QJsonValue &value) {
  const auto object = value.toObject();
  return {object["text"].toString().trimmed(), object["replace"].toBool()};
}

// Reset means inheritance. In particular, never freeze a copy of a parent's
// text in the child or a copy of the release's built-in role in config.json.
void setLayer(QJsonObject &object, const QString &key,
              const PromptInstructions &instructions) {
  if (instructions.Text.isEmpty())
    object.remove(key);
  else
    object.insert(key, layer(instructions));
}

void setProject(QJsonObject &projects, const Project &project,
                QJsonObject entry, const QJsonObject &sessions) {
  if (sessions.isEmpty())
    entry.remove("sessions");
  else
    entry.insert("sessions", sessions);
  if (!entry.contains("project") && sessions.isEmpty())
    projects.remove(project.Directory);
  else {
    entry.insert("projectId", project.Id);
    projects.insert(project.Directory, entry);
  }
}
// The directory name is WorkbenchConversation's own file identity. Store
// preferences in the private data directory, outside both the input's
// directory and the project. No lookup consults the standalone registry.
QString promptPath(const QString &home, const Project &project) {
  return QDir(home).filePath("workbench-prompts/" +
                             QFileInfo(project.Directory).fileName() + ".json");
}

QJsonObject localLayers(const QJsonObject &entry, const QString &session) {
  return {{"file", layer(readLayer(entry["project"]))},
          {"chat", layer(readLayer(entry["sessions"].toObject()[session]))}};
}
} // namespace

bool HarnessController::readWorkbenchPrompts(const Project &project,
                                             QJsonObject &entry,
                                             QString &error) const {
  if (!ProjectStore::readJson(promptPath(DataDirectory, project), entry, error,
                              true))
    return false;
  if (entry["projectId"] != project.Id) {
    entry = {};
    return true;
  }
  if ((!entry.contains("project") || validLayer(entry["project"])) &&
      (!entry.contains("sessions") || entry["sessions"].isObject())) {
    const auto sessions = entry.value("sessions").toObject();
    if (std::all_of(sessions.constBegin(), sessions.constEnd(), validLayer))
      return true;
  }
  error = tr("Invalid system prompt. Enter text to replace the prompt or "
             "restore defaults.");
  return false;
}

bool HarnessController::writeWorkbenchPrompts(const Project &project,
                                              QJsonObject entry,
                                              QString &error) {
  entry["projectId"] = project.Id;
  if (!ProjectStore::writeJson(promptPath(DataDirectory, project), entry,
                               error))
    return false;
  WorkbenchPrompts = std::move(entry);
  return true;
}

QJsonObject HarnessController::workbenchPromptSettings(
    const WorkbenchConversation *preview, const QString &active,
    const QString &id, QString &error) const {
  if (ActiveId.isEmpty() && preview && active == preview->Index.Active &&
      preview->Index.visible(id)) {
    QJsonObject entry;
    if (preview->Snapshot &&
        !readWorkbenchPrompts(*preview->Snapshot, entry, error))
      return {};
    return localLayers(entry, id);
  }
  if (WorkbenchClient && !ActiveId.isEmpty() && active == activeSession().Id &&
      SessionIndexes.value(ActiveId).visible(id))
    return localLayers(WorkbenchPrompts, id);
  error = tr("This conversation is no longer available.");
  return {};
}

bool HarnessController::updateWorkbenchPromptSettings(const QString &target,
                                                      const QJsonObject &before,
                                                      const QJsonObject &layers,
                                                      QString &error) {
  const auto *project = findProject(ActiveId);
  // A history-row editor may change just that visible chat. Recheck the
  // target after acquiring the editor lock; never switch the active session.
  if (!WorkbenchClient || !project ||
      !SessionIndexes.value(ActiveId).visible(target) ||
      localLayers(WorkbenchPrompts, target) != before ||
      (target != activeSession().Id && before["file"] != layers["file"])) {
    error = tr(
        "The project or conversation changed. Reopen settings and try again.");
    return false;
  }
  if (layers.size() != 2 || !validLayer(layers["file"]) ||
      !validLayer(layers["chat"])) {
    error = tr("Invalid system prompt. Enter text to replace the prompt or "
               "restore defaults.");
    return false;
  }
  auto entry = WorkbenchPrompts;
  setLayer(entry, "project", readLayer(layers["file"]));
  auto sessions = entry["sessions"].toObject();
  setLayer(sessions, target, readLayer(layers["chat"]));
  entry["sessions"] = sessions;
  return writeWorkbenchPrompts(*project, entry, error);
}

bool HarnessController::loadPromptSettings(const QJsonObject &config) {
  const auto text = config["additionalInstructions"];
  const auto replace = config["replaceSystemPrompt"];
  const auto projects = config["projectPrompts"];
  if ((!text.isUndefined() && !text.isString()) ||
      (!replace.isUndefined() && !replace.isBool()) ||
      (replace.toBool() && text.toString().trimmed().isEmpty()) ||
      (!projects.isUndefined() && !projects.isObject()))
    return false;
  for (const auto &item : projects.toObject()) {
    const auto entry = item.toObject();
    if (entry["projectId"].toString().isEmpty() ||
        (entry.contains("project") && !validLayer(entry["project"])) ||
        (entry.contains("sessions") && !entry["sessions"].isObject()))
      return false;
    for (const auto &session : entry["sessions"].toObject())
      if (!validLayer(session))
        return false;
  }
  GlobalPrompt = {text.toString().trimmed(), replace.toBool()};
  ProjectPrompts = projects.toObject();
  return true;
}

// Private preferences never come from a project's files. Match both the
// directory and ID so neither a copy nor a new project at an old path inherits.
QJsonObject HarnessController::projectPrompts(const Project &project) const {
  if (WorkbenchClient)
    return WorkbenchPrompts;
  const auto entry = ProjectPrompts[project.Directory].toObject();
  return entry["projectId"].toString() == project.Id ? entry : QJsonObject{};
}

QVariantMap HarnessController::promptSettings() {
  return promptSnapshot(activeSession());
}

QVariantMap HarnessController::promptSettingsFor(const QVariantMap &target) {
  const auto request = QJsonObject::fromVariantMap(target);
  const auto projectId = request.value("projectId").toString();
  const auto index = SessionIndexes.constFind(projectId);
  const auto id = request.value("sessionId");
  // Choosing a project starts with its last main conversation. An explicit
  // empty string, in contrast, always means its original conversation.
  if (WorkbenchClient || !WorkbenchAttachment.isEmpty() ||
      index == SessionIndexes.cend() ||
      request.size() != (id.isUndefined() ? 1 : 2) ||
      (!id.isUndefined() &&
       (!id.isString() || !index->visible(id.toString())))) {
    emit operationError(tr(
        "The project or conversation changed. Reopen settings and try again."));
    return {};
  }
  return promptSnapshot({projectId, id.toString(index->Active)});
}

QVariantMap HarnessController::promptSnapshot(const SessionKey &session) const {
  const auto *project = findProject(session.ProjectId);
  const auto entry = project ? projectPrompts(*project) : QJsonObject{};
  return QJsonObject{
      {"projectId", session.ProjectId},
      {"sessionId", session.Id},
      {"projectName", project ? project->Name : QString{}},
      {"sessionTitle",
       project ? conversationTitle(Conversations.value(session)) : QString{}},
      {"global", layer(GlobalPrompt)},
      {"project", layer(readLayer(entry["project"]))},
      {"session",
       layer(readLayer(entry["sessions"].toObject().value(session.Id)))}}
      .toVariantMap();
}

bool HarnessController::updateAdditionalInstructions(const QString &text) {
  return updatePromptSettings(
      {{"global", layer({text, false}).toVariantMap()}});
}

bool HarnessController::updatePromptSettings(const QVariantMap &changes) {
  const auto patch = QJsonObject::fromVariantMap(changes);
  const auto stale = [this] {
    emit operationError(tr(
        "The project or conversation changed. Reopen settings and try again."));
    return false;
  };
  const auto invalid = [this] {
    emit operationError(tr("Invalid system prompt. Enter text to replace the "
                           "prompt or restore defaults."));
    return false;
  };
  if (WorkbenchClient || !WorkbenchAttachment.isEmpty())
    return stale();
  if (patch.contains("global") && !validLayer(patch["global"]))
    return invalid();

  // Explicit edits are grouped by project ID, then by main conversation ID.
  // The original single-target protocol remains bound to the active chat:
  // a stale dialog must not silently become a cross-project write.
  auto targets = patch.value("targets").toObject();
  if (patch.contains("targets")) {
    if (targets.isEmpty() || patch.size() != (patch.contains("global") ? 2 : 1))
      return invalid();
  } else if (patch.contains("project") || patch.contains("session")) {
    const auto session = activeSession();
    if (patch["projectId"] != QJsonValue(session.ProjectId) ||
        (patch.contains("session") &&
         patch["sessionId"] != QJsonValue(session.Id)))
      return stale();
    QJsonObject group;
    if (patch.contains("project"))
      group["project"] = patch["project"];
    if (patch.contains("session"))
      group["sessions"] = QJsonObject{{session.Id, patch["session"]}};
    targets.insert(session.ProjectId, group);
  } else if (!patch.contains("global")) {
    return invalid();
  }
  // Stage all layers before changing live preferences, even when the last
  // conversation was archived or deleted while settings were open.
  auto projects = ProjectPrompts;
  for (auto it = targets.constBegin(); it != targets.constEnd(); ++it) {
    const auto *project = findProject(it.key());
    if (!project)
      return stale();
    const auto group = it.value().toObject();
    const auto edits = group.value("sessions").toObject();
    if (group.isEmpty() ||
        group.size() !=
            int(group.contains("project")) + int(!edits.isEmpty()) ||
        (group.contains("project") && !validLayer(group["project"])))
      return invalid();
    auto entry = projectPrompts(*project);
    auto sessions = entry.value("sessions").toObject();
    if (group.contains("project"))
      setLayer(entry, "project", readLayer(group["project"]));
    const auto index = SessionIndexes.value(project->Id);
    for (auto edit = edits.constBegin(); edit != edits.constEnd(); ++edit) {
      if (!index.visible(edit.key()))
        return stale();
      if (!validLayer(edit.value()))
        return invalid();
      setLayer(sessions, edit.key(), readLayer(edit.value()));
    }
    setProject(projects, *project, entry, sessions);
  }
  const auto previous = GlobalPrompt;
  if (patch.contains("global"))
    GlobalPrompt = readLayer(patch["global"]);
  ProjectPrompts.swap(projects);
  QString error;
  if (!saveSettings(error)) {
    GlobalPrompt = previous;
    ProjectPrompts.swap(projects);
    emit operationError(error);
    return false;
  }
  emit settingsChanged();
  return true;
}

void HarnessController::forgetSessionPrompt(const Project &project,
                                            const QString &id) {
  const auto entry = projectPrompts(project);
  auto sessions = entry["sessions"].toObject();
  if (!sessions.contains(id))
    return;
  sessions.remove(id);
  QString error;
  if (WorkbenchClient) {
    auto updated = entry;
    updated["sessions"] = sessions;
    if (!writeWorkbenchPrompts(project, updated, error))
      emit operationError(error);
    return;
  }
  setProject(ProjectPrompts, project, entry, sessions);
  if (!saveSettings(error))
    emit operationError(error);
}

PromptInstructions
HarnessController::resolvedPrompt(const Project &project,
                                  const std::optional<QString> &session) const {
  auto result = GlobalPrompt;
  const auto apply = [&result](const PromptInstructions &next) {
    if (next.Replace)
      result = next;
    else if (!next.Text.isEmpty()) {
      if (!result.Text.isEmpty())
        result.Text += "\n\n";
      result.Text += next.Text;
    }
  };
  const auto entry = projectPrompts(project);
  apply(readLayer(entry["project"]));
  // Independent side chats get the project rules, not a main chat's private
  // text.
  if (session)
    apply(readLayer(entry["sessions"].toObject().value(*session)));
  return result;
}

} // namespace neverd::harness
