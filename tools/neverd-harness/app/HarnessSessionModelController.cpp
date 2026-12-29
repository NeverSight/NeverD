//===- HarnessSessionModelController.cpp - Per-chat model choices ---------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// Overlay a model ID and/or effort at dispatch. The provider, credentials,
/// tools and authorization always belong to the configured connection.
//===----------------------------------------------------------------------===//
#include "HarnessController.h"
#include "HarnessWorkbenchController.h"
#include "models/ModelDefaults.h"
#include "runtime/Collaboration.h"

#include <QCoreApplication>
#include <QCryptographicHash>
#include <QDir>
#include <QFile>
#include <QJsonDocument>
#include <algorithm>
#include <utility>

namespace neverd::harness {
namespace {
QJsonArray effortLevels(const ModelProfile &profile) {
  auto supported =
      profile.Capabilities["effort"].toObject()["supported_levels"].toArray();
  if (supported.isEmpty())
    supported = {"low", "medium", "high", "xhigh", "max"};
  QJsonArray result{""};
  if (profile.officialDeepSeek()) {
    result.append("off");
    for (const auto *key : {"low", "high", "max"})
      if (supported.contains(key) ||
          (QLatin1StringView(key) == "high" &&
           (supported.contains("medium") || supported.contains("xhigh"))))
        result.append(key);
  } else {
    for (const auto &level : supported)
      result.append(level);
  }
  return result;
}

QString digest(const QJsonArray &identity) {
  return QString::fromLatin1(
      QCryptographicHash::hash(
          QJsonDocument(identity).toJson(QJsonDocument::Compact),
          QCryptographicHash::Sha256)
          .toHex());
}

QString provider(ModelProfile profile) {
  if (profile.Plan == Subscription::OpenCodeGo)
    return digest({subscriptionId(profile.Plan), profile.BaseUrl});
  // Changing the model's wire format within one connection must not
  // invalidate the choices made in other chats on that connection.
  if (profile.ProtocolDefault)
    profile.Protocol = *profile.ProtocolDefault;
  QJsonArray route{profile.protocolName(), profile.endpoint().toString()};
  if (profile.subscribed())
    route.append(subscriptionId(profile.Plan));
  return digest(route);
}

bool validFields(const QJsonObject &overrides) {
  for (auto it = overrides.begin(); it != overrides.end(); ++it)
    if ((it.key() != "model" && it.key() != "effort") || !it.value().isString())
      return false;
  return true;
}

QJsonObject choices(const ModelProfile &base, const QJsonObject &stored) {
  if (stored.isEmpty() || base.Model.isEmpty() ||
      stored["provider"] != provider(base))
    return {};
  return stored["overrides"].toObject();
}

ModelProfile apply(ModelProfile base, const QJsonObject &stored) {
  const auto overrides = choices(base, stored);
  const auto model = overrides["model"].toString(base.Model);
  if (model == base.Model && base.ProtocolDefault)
    base.applyModelRoute();
  if (overrides.isEmpty())
    return base;
  if (model != base.Model) {
    // Never carry another ID's metadata across a model change. Hints
    // come from an explicitly opened list; no lookup occurs at dispatch.
    base.Model = model;
    base.Capabilities =
        ModelProfile::capabilities(stored["capabilities"].toObject());
    base.applyModelRoute();
    const int window = stored["contextTokens"].toInt();
    const int maximum = base.Capabilities["max_output_tokens"].toInt();
    const auto limits =
        modelDefaults(model, QUrl(base.BaseUrl), window, maximum);
    if (base.UseModelDefaults || base.FollowModelContext)
      base.ContextTokens = limits.ContextTokens;
    else if (limits.Known || window > 1)
      base.ContextTokens = std::min(base.ContextTokens, limits.ContextTokens);
    if (base.UseModelDefaults)
      base.OutputTokens = limits.OutputTokens;
    else if (limits.Known || maximum > 0)
      base.OutputTokens = std::min(base.OutputTokens, limits.OutputTokens);
    base.OutputTokens = std::min(base.OutputTokens, base.ContextTokens - 1);
  }
  // Absence means inherit; an explicit empty string is the Auto setting.
  base.ReasoningEffort = overrides["effort"].toString(base.ReasoningEffort);
  // An inherited effort can become unavailable after a model change.
  // Match the picker's Auto fallback instead of sending an invalid level.
  if (!base.ReasoningEffort.isEmpty() &&
      !effortLevels(base).contains(base.officialDeepSeek()
                                       ? base.deepSeekEffort()
                                       : base.ReasoningEffort))
    base.ReasoningEffort.clear();
  return base;
}

QString displayEffort(const ModelProfile &model) {
  return model.officialDeepSeek() ? model.deepSeekEffort()
                                  : model.ReasoningEffort;
}

QJsonObject options(const ModelProfile &model) {
  return {{"model", model.Model},
          {"effort", displayEffort(model)},
          {"levels", effortLevels(model)}};
}

QJsonObject view(const ModelProfile &base, const QJsonObject &stored) {
  const auto current = apply(base, stored);
  auto result = options(current);
  if (current.ProtocolDefault)
    result["activeProtocol"] = current.protocolName();
  if (current.Capabilities.contains("effort"))
    result["capabilities"] =
        QJsonObject{{"effort", current.Capabilities["effort"]}};
  result["overrides"] = choices(base, stored);
  result["globalModel"] = base.Model;
  result["globalEffort"] = displayEffort(base);
  return result;
}

QString unsupportedEffort() {
  return QCoreApplication::translate(
      "neverd::harness::ModelProfile",
      "Unsupported reasoning effort. Leave it empty for Auto.");
}
} // namespace

QString HarnessController::modelChoicePath(const QString &directory,
                                           const SessionKey &session,
                                           bool workbench) const {
  // In a read-only workbench preview the project may not exist yet. Its
  // binding directory is already stable, including for the empty first ID.
  const auto name = digest(
      {directory, workbench ? QStringLiteral("workbench") : session.ProjectId,
       session.Id});
  return QDir(DataDirectory).filePath("session-models/" + name + ".json");
}

bool HarnessController::loadSessionModel(const Project &project,
                                         const QString &id, QString &error) {
  const SessionKey session{project.Id, id};
  QJsonObject stored;
  if (!ProjectStore::readJson(
          modelChoicePath(project.Directory, session, WorkbenchClient), stored,
          error, true))
    return false;
  if (stored.isEmpty())
    return true;
  if (!stored["provider"].isString() || !stored["overrides"].isObject() ||
      !validFields(stored["overrides"].toObject())) {
    error = tr("Invalid model settings for this chat.");
    return false;
  }
  SessionModels.insert(session, stored);
  return true;
}

void HarnessController::forgetSessionModel(const Project &project,
                                           const QString &id) {
  const auto path =
      modelChoicePath(project.Directory, {project.Id, id}, WorkbenchClient);
  if (QFile::exists(path) && !QFile::remove(path))
    emit operationError(
        tr("Could not reset the model settings for this chat."));
}

ModelProfile
HarnessController::effectiveModel(const SessionKey &session) const {
  auto profile = apply(Profile, SessionModels.value(session));
  profile.bindConversation(session.ProjectId, session.Id);
  if (WorkbenchEffort && session == activeSession())
    profile.ReasoningEffort = *WorkbenchEffort;
  return profile;
}

ModelProfile HarnessController::chatModel(bool side) const {
  return effectiveModel(
      side ? SessionKey{ActiveId, ActiveSideIds.value(activeSession())}
           : activeSession());
}

QVariantMap HarnessController::sessionModelView(const SessionKey &session,
                                                bool side) const {
  auto state = view(Profile, SessionModels.value(session));
  state["supportsImages"] = effectiveModel(session).allowsImages();
  state["projectId"] = session.ProjectId;
  state["sessionId"] = session.Id;
  state["side"] = side;
  return state.toVariantMap();
}

QVariantMap HarnessController::sessionModel() const {
  return ActiveId.isEmpty() ? QVariantMap{}
                            : sessionModelView(activeSession(), false);
}

QVariantMap HarnessController::sideSessionModel() const {
  const auto *chat = sideChat();
  return chat ? sessionModelView({ActiveId, chat->id()}, true) : QVariantMap{};
}

bool HarnessController::saveSessionModel(
    const QString &directory, const SessionKey &session, bool workbench,
    const ModelProfile &base, const QJsonObject &overrides, QString &error) {
  if (!validFields(overrides)) {
    error = tr("Invalid model settings for this chat.");
    return false;
  }
  const auto path = modelChoicePath(directory, session, workbench);
  if (overrides.isEmpty()) {
    if (QFile::exists(path) && !QFile::remove(path)) {
      error = tr("Could not reset the model settings for this chat.");
      return false;
    }
    SessionModels.remove(session);
  } else {
    auto selected = overrides;
    QJsonObject stored{{"provider", provider(base)}};
    if (selected.contains("model")) {
      const auto id = selected["model"].toString().trimmed();
      selected["model"] = id;
      auto previous = SessionModels.value(session);
      // Before the first workbench turn the preview is not in SessionModels.
      // Changing only its effort must retain the chosen model's limits.
      if (session.ProjectId.isEmpty() &&
          !ProjectStore::readJson(path, previous, error, true))
        return false;
      if (choices(base, previous)["model"] == id)
        stored = previous;
      if (id == base.Model) {
        stored["capabilities"] = base.Capabilities;
        stored.remove("contextTokens");
      } else if (!ListedModels.isEmpty() && ListedFor == base.identity()) {
        for (const auto &item : std::as_const(ListedModels)) {
          const auto entry = item.toObject();
          if (entry["id"] != id)
            continue;
          stored["capabilities"] = entry["capabilities"];
          stored["contextTokens"] = entry["contextTokens"];
          break;
        }
      }
    }
    stored["overrides"] = selected;
    const auto candidate = apply(base, stored);
    if (!base.validate(error) || !candidate.validate(error))
      return false;
    if (selected.contains("effort") &&
        !effortLevels(candidate).contains(selected["effort"])) {
      error = unsupportedEffort();
      return false;
    }
    if (!ProjectStore::writeJson(path, stored, error))
      return false;
    if (!session.ProjectId.isEmpty())
      SessionModels.insert(session, stored);
  }
  WorkbenchEffort.reset();
  return true;
}

bool HarnessController::updateSessionModel(const QVariantMap &changes) {
  const auto request = QJsonObject::fromVariantMap(changes);
  const bool side = request["side"].toBool();
  const auto *project = findProject(ActiveId);
  const auto *chat = side ? sideChat() : nullptr;
  const SessionKey session{ActiveId, chat ? chat->id() : activeSession().Id};
  if (!project || (side && !chat) || request.size() != 4 ||
      !request["side"].isBool() || !request["overrides"].isObject() ||
      request["projectId"] != ActiveId || request["sessionId"] != session.Id) {
    emit operationError(tr("This conversation is no longer available."));
    return false;
  }
  QString error;
  if (!saveSessionModel(project->Directory, session, false, Profile,
                        request["overrides"].toObject(), error)) {
    emit operationError(error);
    return false;
  }
  if (!side)
    if (auto *channel = Channels.value(session.ProjectId))
      channel->leave(session.Id);
  if (auto *runtime = chatRuntime(side))
    runtime->discardCompaction();
  emit sessionModelChanged();
  emit runChanged();
  return true;
}

void HarnessController::addWorkbenchModels(QJsonObject &result,
                                           const WorkbenchConversation *preview,
                                           bool readSettings) const {
  // A preview can read a saved choice, but must not load a key, acquire
  // the project editor lock, or create a workbench just to populate a menu.
  QString error;
  QJsonObject config;
  const bool fromDisk = preview || readSettings;
  const auto saved =
      fromDisk ? readConfiguredModel(config, error) : std::nullopt;
  result["options"] = QJsonObject{};
  result["sessionModel"] = QJsonObject{};
  if (fromDisk && !saved)
    return;
  const auto &base = fromDisk ? *saved : Profile;
  if (base.Model.isEmpty())
    return;
  // A global change can be hidden by both local picks. Refresh the
  // connection before sending even when the two visible labels match.
  if (!preview && readSettings && base.toJson() != Profile.toJson())
    result["refreshModel"] = true;
  QJsonObject stored;
  if (ActiveId.isEmpty()) {
    const auto path =
        modelChoicePath(preview->Directory, {{}, preview->Index.Active}, true);
    ProjectStore::readJson(path, stored, error, true);
  } else {
    stored = SessionModels.value(activeSession());
  }
  auto state = view(base, stored);
  state["globalLevels"] = effortLevels(base);
  auto manual = base;
  manual.Capabilities = {};
  state["manualLevels"] = effortLevels(manual);
  QJsonObject fields;
  for (const auto *key : {"model", "effort", "levels"})
    fields.insert(key, state.take(key));
  // Offer IDs already chosen for this binding, never a list from other
  // projects. A new ID can also be entered without a model-list request.
  QStringList models;
  if (state["overrides"].toObject().contains("model"))
    models.append(fields["model"].toString());
  if (const auto index = SessionIndexes.constFind(ActiveId);
      index != SessionIndexes.cend()) {
    for (const auto &id : index->Ids) {
      if (index->Archived.contains(id))
        continue;
      const auto model =
          choices(base, SessionModels.value({ActiveId, id}))["model"]
              .toString();
      if (!model.isEmpty() && model != base.Model && !models.contains(model))
        models.append(model);
    }
  }
  state["models"] = QJsonArray::fromStringList(models);
  result["options"] = fields;
  result["sessionModel"] = state;
}

QJsonArray HarnessController::workbenchModelChoices() const {
  // Global settings can change in the other application during a lookup.
  // Never offer IDs or effort limits from a superseded connection.
  QString error;
  QJsonObject config;
  auto base = readConfiguredModel(config, error);
  if (!base || ListedFor != base->identity())
    return {};
  QJsonArray choices;
  for (const auto &value : ListedModels) {
    const auto item = value.toObject();
    QJsonObject row{{"id", item["id"]}, {"displayName", item["displayName"]}};
    base->Capabilities = item["capabilities"].toObject();
    if (base->Capabilities.contains("effort"))
      row["levels"] = effortLevels(*base);
    choices.append(row);
  }
  return choices;
}

bool HarnessController::updateWorkbenchModel(
    const WorkbenchConversation *preview, const QString &id,
    const QJsonObject &overrides, QString &error) {
  const auto *project = findProject(ActiveId);
  const auto session =
      project ? activeSession() : SessionKey{{}, preview->Index.Active};
  if (session.Id != id) {
    error = tr("This conversation is no longer available.");
    return false;
  }
  QJsonObject config;
  const auto saved = readConfiguredModel(config, error);
  if (!saved)
    return false;
  return saveSessionModel(project ? project->Directory : preview->Directory,
                          session, true, *saved, overrides, error);
}

bool HarnessController::setWorkbenchEffort(const QString &level,
                                           QString &error) {
  if (WorkbenchAttachment.isEmpty() ||
      !effortLevels(effectiveModel(activeSession())).contains(level)) {
    error = unsupportedEffort();
    return false;
  }
  // Legacy workbench clients sent a temporary effort with their question.
  WorkbenchEffort = level;
  return true;
}
} // namespace neverd::harness
