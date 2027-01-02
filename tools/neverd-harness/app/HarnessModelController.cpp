//===- HarnessModelController.cpp - Desktop AI actions --------------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// Capture run configuration and route asynchronous updates by project
/// identity.
//===----------------------------------------------------------------------===//
#include "Config.h"
#include "ConversationTitle.h"
#include "HarnessController.h"
#include "HarnessWorkbenchController.h"
#include "ReplyVersions.h"
#include "models/Credentials.h"
#include "models/ModelDefaults.h"
#include "models/ModelMetadataLookup.h"
#include "platform/AppPaths.h"
#include "project/ImageStore.h"
#include "project/MemoryStore.h"
#include "runtime/Advisor.h"
#include "runtime/BatchPlan.h"
#include "runtime/Collaboration.h"
#include "runtime/CollaborationAgent.h"
#include "runtime/ProjectWork.h"

#include "neverd/plugin/Config.h"

#include <QCoreApplication>
#include <QDateTime>
#include <QDir>
#include <QFutureWatcher>
#include <QPair>
#include <QUuid>
#include <QtConcurrentRun>
#include <algorithm>
#include <limits>
#include <utility>

namespace neverd::harness {
namespace {
QVariantMap publicSettings(const ModelProfile &profile) {
  auto value = profile.toJson();
  value.remove("credentialId");
  // The public form also advertises support while the setting is off.
  // Clients connected to an older runtime must not silently save a fallback
  // protocol as the only protocol.
  if (!profile.subscribed())
    value["autoProtocol"] = profile.ProtocolDefault.has_value();
  value["hasKey"] = !profile.subscribed() && !profile.CredentialId.isEmpty();
  return value.toVariantMap();
}
} // namespace

QVariantMap HarnessController::modelSettings() const {
  return publicSettings(Profile);
}

QVariantMap HarnessController::savedSubscriptions() const {
  QVariantMap result;
  for (auto it = SavedSubscriptions.cbegin(); it != SavedSubscriptions.cend();
       ++it)
    result.insert(it.key(), publicSettings(it.value()));
  return result;
}

QVariantMap HarnessController::savedApiSettings() const {
  if (!Profile.subscribed())
    return {};
  auto settings = publicSettings(BeforeSubscription.value_or(ModelProfile{}));
  // Distinguish a deliberate switch from older forms that omit the field.
  settings["subscription"] = "";
  return settings;
}

QVariantMap HarnessController::subscriptionLogin() const {
  auto state = Login.state();
  const auto provider = Login.provider();
  if (provider != Subscription::None)
    state["provider"] = subscriptionId(provider);
  if (state["status"] == "approved") {
    auto profile = Profile.Plan == provider
                       ? Profile
                       : SavedSubscriptions.value(
                             subscriptionId(provider),
                             ModelProfile::subscriptionDefaults(provider));
    profile.MaxAgents = Profile.MaxAgents;
    profile.MaxDepth = Profile.MaxDepth;
    profile.TimeoutSeconds = Profile.TimeoutSeconds;
    auto settings = publicSettings(profile);
    settings["subscriptionDraft"] = true;
    state["settings"] = settings;
  }
  return state;
}

void HarnessController::beginSubscriptionLogin(const QString &provider) {
  if (!credentialBusy())
    Login.start(subscriptionFor(provider));
}

void HarnessController::openSubscriptionLogin() {
  const auto url = Login.browserUrl();
  if (!url.isEmpty())
    emit desktopUrlRequested(url, tr("Could not open the link."));
}

void HarnessController::cancelSubscriptionLogin() { Login.cancel(); }

bool HarnessController::signOutSubscription(const QString &provider) {
  if (credentialBusy() || subscriptionFor(provider) == Subscription::None)
    return false;
  if (subscriptionId(Profile.Plan) == provider) {
    const auto previous = BeforeSubscription.value_or(ModelProfile{});
    return commitModelSettings(previous, McpPath, {}, /*signOut=*/true);
  }
  if (!SavedSubscriptions.contains(provider))
    return false;
  const auto previous = SavedSubscriptions.take(provider);
  QString error;
  if (!saveSettings(error)) {
    SavedSubscriptions.insert(provider, previous);
    emit operationError(error);
    return false;
  }
  removeCredential(previous);
  emit settingsChanged();
  emit modelSettingsSaved();
  return true;
}

bool HarnessController::running() const {
  const auto *runtime = Runtimes.value(activeSession());
  return runtime && runtime->running();
}
QVariantList HarnessController::progress() const {
  const auto *runtime = Runtimes.value(activeSession());
  return runtime ? runtime->progress() : QVariantList{};
}
bool HarnessController::hasExperts() const {
  const auto *runtime = Runtimes.value(activeSession());
  return runtime && runtime->hasExperts();
}

QVariantMap HarnessController::expertLimits() const {
  return {{"nameLength", kSubagentNameCharacters},
          {"questionLength", model_limits::kMaxToolTextCharacters},
          {"seconds", kDefaultExpertSeconds},
          {"maxSeconds", std::numeric_limits<int>::max()},
          {"attempts", kDefaultExpertAttempts},
          {"maxAttempts", std::numeric_limits<int>::max()},
          {"tokens", kDefaultExpertTokens},
          {"timeout", plugin::limits::kDefaultActionTimeoutMs},
          {"minTimeout", plugin::limits::kMinActionTimeoutMs},
          {"maxTimeout", plugin::limits::kMaxActionTimeoutMs}};
}

QVariantList HarnessController::expertTeam() const {
  const auto *runtime = Runtimes.value(activeSession());
  return runtime ? runtime->expertTeam() : QVariantList{};
}

QVariantMap HarnessController::expertBatch() const {
  const auto *runtime = Runtimes.value(activeSession());
  return runtime ? runtime->expertBatch() : QVariantMap{};
}

QVariantMap HarnessController::previewBatch(const QString &manifest) {
  const auto *project = findProject(ActiveId);
  if (!project || Access != ToolAccess::Full || !WorkbenchAttachment.isEmpty())
    return {};
  BatchPlan plan;
  QString error;
  if (!plan.load(*project, manifest, error)) {
    emit operationError(error);
    return {};
  }
  return plan.preview().toVariantMap();
}

QJsonObject HarnessController::rollbackBatch(const QString &manifest,
                                             const QString &expected,
                                             QString &error) const {
  // CLI only: the project and workspace locks have already been acquired.
  const auto *project = findProject(ActiveId);
  if (!project || Access != ToolAccess::Full ||
      !WorkbenchAttachment.isEmpty() || WritingProjects.contains(ActiveId) ||
      hasExperts()) {
    error = "Rollback requires an idle standalone project with full access.";
    return {};
  }
  BatchPlan plan;
  if (!plan.load(*project, manifest, error))
    return {};
  return plan.rollback(expected, error);
}

QVariantMap HarnessController::expertActivity() const {
  const auto *runtime = Runtimes.value(activeSession());
  return runtime ? runtime->expertActivity() : QVariantMap{};
}

ResearchRuntime *HarnessController::ensureRuntime(const SessionKey &session) {
  if (auto *existing = Runtimes.value(session))
    return existing;
  auto *runtime = new ResearchRuntime(this);
  Runtimes.insert(session, runtime);
  // Turn-specific controller connections are replaced at every start and
  // compaction. These belong to the session, not to any one of its turns.
  connect(runtime, &ResearchRuntime::expertProgress, runtime, [this, session] {
    if (session == activeSession())
      emit runChanged();
  });
  connect(runtime, &ResearchRuntime::expertChanged, runtime, [this, session] {
    emit workspaceChanged();
    if (session == activeSession())
      emit runChanged();
  });
  connect(runtime, &ResearchRuntime::batchFinished, runtime,
          [this, session](const QJsonObject &receipt) {
            if (session == activeSession())
              emit batchFinished(receipt);
            if (session.ProjectId == ActiveId)
              refreshFiles();
          });
  connect(runtime, &ResearchRuntime::expertFinished, runtime,
          [this, session](const QJsonObject &receipt) {
            if (session == activeSession())
              emit expertFinished(receipt);
            if (session.ProjectId == ActiveId)
              refreshFiles();
          });
  connect(runtime, &ResearchRuntime::previewStorageError, runtime,
          [this](const QString &error) { emit operationError(error); });
  return runtime;
}

bool HarnessController::armExpertCheck(bool side, const QVariantMap &settings) {
  return prepareExpert(side, settings, Assignment::Arm);
}

bool HarnessController::startExpert(bool side, const QVariantMap &settings) {
  return prepareExpert(side, settings, Assignment::Direct);
}

bool HarnessController::askExpert(bool side, const QVariantMap &settings) {
  return prepareExpert(side, settings, Assignment::Question);
}

bool HarnessController::steerExpert(bool side, const QString &name,
                                    const QString &job, const QString &text) {
  auto *runtime = chatRuntime(side);
  return runtime && runtime->steerExpert(name, job, text);
}

QJsonObject HarnessController::expertReceipt(const QString &name) const {
  const auto *runtime = chatRuntime(false);
  return runtime ? runtime->expertReceipt(name) : QJsonObject{};
}

QString HarnessController::expertAnswer(bool side, const QString &name,
                                        const QString &job) {
  const auto *runtime = chatRuntime(side);
  return runtime ? runtime->expertAnswer(name, job) : QString{};
}

bool HarnessController::startBatch(bool side, const QVariantMap &settings) {
  return prepareExpert(side, settings, Assignment::Batch);
}

bool HarnessController::startSupervisedBatch(const QVariantMap &settings,
                                             SeriesChannel &channel) {
  return prepareExpert(false, settings, Assignment::Batch, &channel);
}

bool HarnessController::prepareExpert(bool side, const QVariantMap &settings,
                                      Assignment mode, SeriesChannel *channel) {
  const auto *project = findProject(ActiveId);
  auto *chat = side ? sideChat() : nullptr;
  if (!project || (side && !chat) || Access != ToolAccess::Full ||
      !WorkbenchAttachment.isEmpty() || WritingProjects.contains(ActiveId) ||
      Profile.MaxAgents < 2 || Profile.MaxDepth < 1 || HeadlessOutputSchema ||
      (side ? !chat->pendingInputs().isEmpty()
            : !pendingInputs().isEmpty() ||
                  Goals.value(activeSession()).Status == "active"))
    return false;
  const auto session = side ? chat->id() : activeSession().Id;
  const auto spec = QJsonObject::fromVariantMap(settings);
  if (spec["projectId"] != project->Id || spec["sessionId"] != session)
    return false;
  auto *runtime = chat ? chat->chatRuntime() : ensureRuntime(activeSession());
  // A direct assignment has a separate run and no authority in the active
  // turn. Never add an approval to a model request already on the wire.
  if (runtime->running() &&
      (mode == Assignment::Arm || !runtime->acceptsExpert()))
    return false;
  QString key, error;
  const auto profile = chatModel(side);
  if (runtime->openConversation(*project, session, error)) {
    if (mode == Assignment::Arm) {
      if (runtime->armExpertCheck(*project, spec, error))
        return true;
    } else if (profile.validate(error) && readModelKey(key, error)) {
      if (mode == Assignment::Batch) {
        if (runtime->startBatch(*project, profile, key, spec, error, channel,
                                side ? nullptr : sharedWork(activeSession())))
          return true;
      } else if (runtime->startExpert(*project, profile, key, resolveMcp(),
                                      resolveWorker(), spec,
                                      completedHistory(side),
                                      mode == Assignment::Question, error))
        return true;
    }
  }
  emit operationError(error);
  return false;
}

bool HarnessController::cancelExpert(bool side, const QString &name,
                                     const QString &job) {
  auto *runtime = chatRuntime(side);
  return runtime && runtime->cancelExpert(name, job);
}

QVariantMap HarnessController::contextUsage() const {
  // Summary and reasoning counts belong to the most recent turn, even
  // after a different model has been chosen for the next one.
  if (const auto *runtime = Runtimes.value(activeSession());
      runtime && !runtime->runId().isEmpty())
    return runtime->contextUsage();
  const auto *project = findProject(ActiveId);
  if (!project)
    return {};
  QJsonObject saved;
  QString error;
  ContextUsage usage;
  const auto directory =
      ProjectStore::sessionDirectory(*project, activeSession().Id);
  auto active = effectiveModel(activeSession());
  const auto totals = ResearchRuntime::savedPreviewTotals(directory);
  QVariantMap result;
  const auto session = SessionUsage::saved(directory);
  if (!session.isEmpty())
    result["sessionTotals"] = session.toVariantMap();
  if (!totals.isEmpty())
    result["previewTotals"] = totals;
  if (!ProjectStore::readJson(QDir(directory).filePath("router/context.json"),
                              saved, error, true) ||
      saved["profile"] != active.identity() ||
      !usage.restore(saved["usage"].toObject()))
    return result;
  if (project->Objects.isEmpty() && WorkbenchAttachment.isEmpty())
    active.OutputTokens = active.chatOutputLimit();
  result.insert(usage.toJson(active).toVariantMap());
  if (saved["plainCheckpoint"].toBool())
    result["checkpointPreview"] =
        saved["usage"].toObject()["checkpointPreview"].toString();
  return result;
}
std::optional<ModelProfile>
HarnessController::formProfile(const QVariantMap &settings, const QString &key,
                               bool clearKey, QString &error,
                               bool requireModel) const {
  auto config = QJsonObject::fromVariantMap(settings);
  const bool draft = config.value("subscriptionDraft").toBool();
  // Neither the form nor an IPC client can supply a credential reference.
  const auto id = config.value("subscription").toString();
  const auto source = id == subscriptionId(Profile.Plan) ? Profile
                      : id.isEmpty()
                          ? BeforeSubscription.value_or(ModelProfile{})
                          : SavedSubscriptions.value(id);
  const auto &stored = source.CredentialId;
  config["credentialId"] = clearKey || draft ? "" : stored;
  auto candidate = ModelProfile::fromJson(config, error);
  if (!candidate || !candidate->validate(error, requireModel))
    return std::nullopt;
  // A test with a key still in the form must not train the saved account.
  if (candidate->ProtocolDefault && key.isEmpty() && !clearKey) {
    candidate->ProtocolHome = DataDirectory;
    candidate->applyModelRoute();
  }
  if (candidate->subscribed()) {
    if (!key.isEmpty() || clearKey ||
        (draft ? Login.provider() != candidate->Plan || Login.bearer().isEmpty()
               : stored.isEmpty())) {
      error = SubscriptionLogin::unavailable();
      return std::nullopt;
    }
    candidate->CredentialHome = DataDirectory;
  } else {
    if (draft || (Profile.subscribed() && !config.contains("subscription"))) {
      error = tr("Choose Custom API to change the API connection.");
      return std::nullopt;
    }
    if (!Credentials::validateKey(key, error) ||
        !keyMayTravel(source, *candidate, key, error))
      return std::nullopt;
  }
  return candidate;
}

bool HarnessController::updateModelSettings(const QVariantMap &settings,
                                            const QString &key, bool clearKey,
                                            const QString &mcpPath) {
  if (credentialBusy()) {
    emit operationError(tr("Accessing the system credential store. Wait a "
                           "moment, then save again."));
    return false;
  }
  QString error;
  auto candidate = formProfile(settings, key, clearKey, error, true);
  if (!candidate) {
    emit operationError(error);
    return false;
  }
  const auto secret =
      candidate->subscribed() && candidate->CredentialId.isEmpty()
          ? Login.credential()
          : key;
  if (secret.isEmpty())
    return commitModelSettings(*candidate, mcpPath, {});
  auto *watcher = new QFutureWatcher<QPair<QString, QString>>(this);
  ++CredentialJobs;
  emit credentialChanged();
  connect(watcher, &QFutureWatcher<QPair<QString, QString>>::finished, this,
          [this, watcher, candidate = *candidate, mcpPath, key]() mutable {
            const auto result = watcher->result();
            watcher->deleteLater();
            --CredentialJobs;
            if (!result.second.isEmpty()) {
              emit credentialChanged();
              emit operationError(result.second);
              return;
            }
            candidate.CredentialId = result.first;
            commitModelSettings(candidate, mcpPath, key);
            emit credentialChanged();
          });
  watcher->setFuture(QtConcurrent::run(
      [directory = DataDirectory, secret, provider = candidate->Plan] {
        QPair<QString, QString> result;
        if (!Credentials(directory, provider)
                 .store(secret, result.first, result.second) &&
            provider != Subscription::None)
          result.second =
              tr("Could not save the subscription login. Unlock the system "
                 "credential store and try again.");
        return result;
      }));
  return true;
}

// A saved key belongs to the server it was saved for; a key in the form is
// typed for the form's server. Either travels only over HTTPS, or over plain
// HTTP to this computer.
bool HarnessController::keyMayTravel(const ModelProfile &source,
                                     const ModelProfile &candidate,
                                     const QString &key, QString &error) const {
  const bool savedKey = key.isEmpty() && !candidate.CredentialId.isEmpty();
  if (savedKey &&
      !ModelProfile::sameServer(source.BaseUrl, candidate.BaseUrl)) {
    error = tr("The API URL now names a different server. Enter the API key "
               "for that server, or remove the saved key.");
    return false;
  }
  if ((savedKey || !key.isEmpty()) && !candidate.carriesKeysSafely()) {
    error = tr("An API key is sent only over HTTPS, or over HTTP to this "
               "computer. Use an HTTPS address for a remote server.");
    return false;
  }
  return true;
}

bool HarnessController::commitModelSettings(const ModelProfile &profile,
                                            const QString &mcpPath,
                                            const QString &newKey,
                                            bool signOut) {
  cancelModelContext();
  StartupContextExpiry = QDeadlineTimer();
  const auto old = Profile;
  const auto previous = BeforeSubscription;
  const auto saved = SavedSubscriptions;
  const bool restoring = old.subscribed() && !profile.subscribed();
  // Switching (including to the custom API) parks the old connection.
  // Sign-out is the only switch that also forgets the previous login.
  auto target = old;
  if (profile.Plan != old.Plan) {
    if (restoring) {
      target = BeforeSubscription.value_or(ModelProfile{});
      BeforeSubscription.reset();
    } else {
      target = SavedSubscriptions.take(subscriptionId(profile.Plan));
    }
    if (!old.subscribed())
      BeforeSubscription = old;
    else if (!signOut)
      SavedSubscriptions.insert(subscriptionId(old.Plan), old);
  }
  Learner.cancel();
  const auto oldMcp = McpPath;
  Profile = profile;
  if (Profile.ProtocolDefault) {
    Profile.ProtocolHome = DataDirectory;
    Profile.applyModelRoute();
  }
  // Only /advisor opts in. Its consent stays with the saved connection.
  const bool replaced =
      Profile.subscribed() && target.CredentialId != Profile.CredentialId;
  if (!signOut) {
    const bool same = target.endpoint() == Profile.endpoint() &&
                      target.Protocol == Profile.Protocol && !replaced;
    Profile.AdvisorModel = same ? target.AdvisorModel : QString{};
    Profile.AutomaticAdvisor = same && target.AutomaticAdvisor;
    Profile.EffortAdvisor = same && target.EffortAdvisor;
  }
  McpPath =
      mcpPath.trimmed().isEmpty() ? QString{} : localPath(mcpPath.trimmed());
  QString error;
  if (!saveSettings(error)) {
    Profile = old;
    BeforeSubscription = previous;
    SavedSubscriptions = saved;
    McpPath = oldMcp;
    if (!newKey.isEmpty() || replaced)
      // The approved draft remains usable if the user retries Save.
      removeCredential(profile, /*revoke=*/false);
    emit operationError(error);
    return false;
  }
  cancelSubscriptionLogin();
  if (restoring && newKey.isEmpty() && !ModelOnly)
    reloadCredential();
  else if (!newKey.isEmpty() || Profile.CredentialId.isEmpty() ||
           Profile.subscribed()) {
    CachedCredentialId = Profile.CredentialId;
    CachedKey = newKey;
    CredentialError.clear();
  }
  if (signOut)
    removeCredential(old);
  else if (!target.CredentialId.isEmpty() &&
           target.CredentialId != Profile.CredentialId)
    removeCredential(target);
  if (old.toJson() != Profile.toJson())
    discardInactiveCompactions(true);
  emit settingsChanged();
  emit credentialChanged();
  emit modelSettingsSaved();
  return true;
}

QString HarnessController::credentialStatus() const {
  return credentialBusy() ? tr("Accessing the system credential store.")
                          : CredentialError;
}

bool HarnessController::readModelKey(QString &key, QString &error) const {
  key.clear();
  if (Profile.subscribed() || Profile.CredentialId.isEmpty())
    return true;
  if (CachedCredentialId != Profile.CredentialId ||
      !CredentialError.isEmpty()) {
    error = credentialBusy()
                ? tr("The API key is still being read. Try again in a moment.")
                : CredentialError;
    if (error.isEmpty())
      error = tr("The API key is not ready. Reload it from the system "
                 "keychain in model settings.");
    return false;
  }
  key = CachedKey;
  return true;
}

static auto readCredential(const QString &directory, const QString &id) {
  return QtConcurrent::run([directory, id] {
    QPair<QString, QString> result;
    Credentials(directory).read(id, result.first, result.second);
    return result;
  });
}

void HarnessController::reloadCredential() {
  if (credentialBusy())
    return;
  CachedCredentialId.clear();
  CachedKey.clear();
  CredentialError.clear();
  if (Profile.subscribed() || Profile.CredentialId.isEmpty()) {
    refreshModelContext();
    emit credentialChanged();
    return;
  }
  const auto id = Profile.CredentialId;
  auto *watcher = new QFutureWatcher<QPair<QString, QString>>(this);
  ++CredentialJobs;
  emit credentialChanged();
  connect(watcher, &QFutureWatcher<QPair<QString, QString>>::finished, this,
          [this, watcher, id] {
            const auto result = watcher->result();
            watcher->deleteLater();
            --CredentialJobs;
            CachedCredentialId = id;
            CachedKey = result.first;
            CredentialError = result.second;
            refreshModelContext();
            emit credentialChanged();
          });
  watcher->setFuture(readCredential(DataDirectory, id));
}

void HarnessController::removeCredential(const ModelProfile &profile,
                                         bool revoke) {
  auto *watcher = new QFutureWatcher<bool>(this);
  ++CredentialJobs;
  emit credentialChanged();
  connect(watcher, &QFutureWatcher<bool>::finished, this, [this, watcher] {
    const bool removed = watcher->result();
    watcher->deleteLater();
    --CredentialJobs;
    if (!removed)
      emit operationError(tr("Settings were updated, but the old credential "
                             "could not be removed. Check the permissions of "
                             "the system credential store."));
    emit credentialChanged();
  });
  watcher->setFuture(
      QtConcurrent::run([directory = DataDirectory, id = profile.CredentialId,
                         provider = profile.Plan, revoke] {
        if (provider != Subscription::None && revoke)
          return removeSubscriptionCredential(provider, directory, id);
        return Credentials(directory, provider).remove(id);
      }));
}
std::optional<ModelProfile>
HarnessController::connectionProfile(const QVariantMap &settings,
                                     QString &secret, bool clearKey,
                                     QString &error, bool requireModel) const {
  auto profile = formProfile(settings, secret, clearKey, error, requireModel);
  if (!profile)
    return std::nullopt;
  if (profile->subscribed()) {
    if (profile->CredentialId.isEmpty())
      secret = Login.bearer();
  } else if (secret.isEmpty() && !profile->CredentialId.isEmpty()) {
    // An inactive API key is not cached while a subscription is active.
    // Read it for this form request only, after the saved-host check.
    if (Profile.subscribed())
      profile->CredentialHome = DataDirectory;
    else if (!readModelKey(secret, error))
      return std::nullopt;
  }
  return profile;
}

// The settings form waits for the list it asked for and cancels it when it
// closes. Nothing else ends a request without answering it, so a save that
// fails leaves the form with its list.
void HarnessController::requestModelList(int requestId,
                                         const QVariantMap &settings,
                                         const QString &key, bool clearKey) {
  if (requestId <= 0)
    return;
  cancelModelList();
  QString error, secret = key;
  const auto profile = connectionProfile(settings, secret, clearKey, error,
                                         /*requireModel=*/false);
  if (!profile) {
    emit modelListResolved(requestId, {}, error);
    return;
  }
  // A connection typed in global settings is not a source of per-chat
  // limits. Cache only the saved connection, also checked again on save.
  auto source = profile->identity();
  if (!key.isEmpty() || clearKey || source != Profile.identity())
    source.clear();
  createModelList(requestId, source)
      ->start(*profile, secret, ModelMetadataLookup::Query::List);
}

// Workbench previews have no loaded profile. An explicit list request
// can read the saved connection, but must not prepare analysis, start
// context discovery, open the project for writing, or accept a URL/key
// from the plugin.
void HarnessController::requestWorkbenchModelList(
    const WorkbenchConversation *preview, const QString &id, int requestId) {
  if (running() ||
      id != (ActiveId.isEmpty() ? preview->Index.Active : activeSession().Id)) {
    emit modelListResolved(requestId, {},
                           tr("This conversation is no longer available."));
    return;
  }
  // A refresh replaces the staged list only on success. The current ID
  // still needs its advertised limits after a failure or Escape.
  cancelModelLookup();
  QString error;
  QJsonObject config;
  const auto profile = readConfiguredModel(config, error);
  if (!profile || !profile->validate(error)) {
    emit modelListResolved(requestId, {}, error);
    return;
  }
  const auto source = profile->identity();
  auto *lookup = createModelList(requestId, source);
  QString cached;
  if (profile->subscribed() || profile->CredentialId.isEmpty() ||
      (source == Profile.identity() && readModelKey(cached, error))) {
    lookup->start(*profile, cached, ModelMetadataLookup::Query::List);
    return;
  }
  auto *watcher = new QFutureWatcher<QPair<QString, QString>>(lookup);
  connect(watcher, &QFutureWatcher<QPair<QString, QString>>::finished, lookup,
          [this, lookup, watcher, profile = *profile, requestId] {
            // Escape may have cancelled this lookup during a keychain prompt.
            if (ListLookup != lookup)
              return;
            const auto [key, error] = watcher->result();
            if (!error.isEmpty()) {
              cancelModelLookup();
              emit modelListResolved(requestId, {}, error);
              return;
            }
            lookup->start(profile, key, ModelMetadataLookup::Query::List);
          });
  watcher->setFuture(readCredential(DataDirectory, profile->CredentialId));
}

ModelMetadataLookup *HarnessController::createModelList(int requestId,
                                                        const QString &source) {
  auto *lookup = new ModelMetadataLookup(this);
  ListLookup = lookup;
  connect(lookup, &ModelMetadataLookup::listed, this,
          [this, lookup, requestId, source](const QJsonArray &models,
                                            const QString &error) {
            lookup->deleteLater();
            ListLookup = nullptr;
            // saveSessionModel checks the connection identity again at
            // commit. The workbench preview need not load it into Profile.
            if (!models.isEmpty() && !source.isEmpty()) {
              ListedFor = source;
              ListedModels = models;
            }
            emit modelListResolved(requestId, models, error);
          });
  return lookup;
}

void HarnessController::cancelModelList() {
  ListedFor.clear();
  ListedModels = {};
  cancelModelLookup();
}

void HarnessController::cancelModelLookup() {
  if (!ListLookup)
    return;
  ListLookup->cancel();
  ListLookup->deleteLater();
  ListLookup = nullptr;
}

void HarnessController::requestModelContext(int requestId,
                                            const QVariantMap &settings,
                                            const QString &key, bool clearKey) {
  if (requestId <= 0)
    return;
  QString error, secret = key;
  // A new Go model can declare its protocol in the catalog itself.
  const auto profile =
      connectionProfile(settings, secret, clearKey, error,
                        settings.value("subscription") != "opencode-go");
  if (!profile) {
    cancelModelContext();
    emit modelContextResolved(requestId, 0, error);
    return;
  }
  // Opening settings at launch can race the refresh of the saved profile.
  // Join that request or consume its recent result once, including a miss.
  if (Profile.FollowModelContext && key.isEmpty() && !clearKey &&
      profile->Plan == Profile.Plan &&
      profile->CredentialId == Profile.CredentialId &&
      profile->Protocol == Profile.Protocol &&
      profile->Model == Profile.Model &&
      profile->endpoint() == Profile.endpoint() &&
      profile->AnthropicVersion == Profile.AnthropicVersion) {
    if (ContextLookup && !ContextRequestId) {
      ContextRequestId = requestId;
      return;
    }
    if (!StartupContextExpiry.hasExpired()) {
      StartupContextExpiry = QDeadlineTimer();
      emit modelContextResolved(requestId, StartupContextTokens, {},
                                StartupCapabilities);
      return;
    }
  }
  cancelModelContext();
  startModelContext(requestId, *profile, secret);
}

void HarnessController::refreshModelContext() {
  // Both desktop frontends load a saved profile. Existing runs keep their
  // own snapshot while new runs pick up a refreshed window.
  QString error, key;
  if (!Profile.FollowModelContext || ContextLookup ||
      !Profile.validate(error) || !readModelKey(key, error))
    return;
  startModelContext(0, Profile, key);
}

void HarnessController::startModelContext(int requestId,
                                          const ModelProfile &profile,
                                          const QString &key) {
  StartupContextExpiry = QDeadlineTimer();
  auto *lookup = new ModelMetadataLookup(this);
  ContextLookup = lookup;
  ContextRequestId = requestId;
  connect(lookup, &ModelMetadataLookup::resolved, this,
          [this, lookup, refresh = requestId == 0](int tokens,
                                                   const QJsonObject &caps) {
            lookup->deleteLater();
            ContextLookup = nullptr;
            if (ContextRequestId)
              emit modelContextResolved(ContextRequestId, tokens, {}, caps);
            else {
              StartupContextTokens = tokens;
              StartupCapabilities = caps;
              StartupContextExpiry.setRemainingTime(
                  model_limits::kStartupContextReuseMs);
            }
            if (!refresh)
              return;
            // Keep the last confirmed value if the server cannot be reached.
            const auto previous = Profile;
            if (Profile.UseModelDefaults) {
              if (tokens <= 1 && caps.isEmpty())
                return;
              // A partial answer is not permission to drop a known ceiling.
              auto current = caps;
              if (!current.contains("max_output_tokens") &&
                  Profile.Capabilities.contains("max_output_tokens"))
                current["max_output_tokens"] =
                    Profile.Capabilities["max_output_tokens"];
              const auto limits =
                  modelDefaults(Profile.Model, QUrl(Profile.BaseUrl),
                                tokens > 1 ? tokens : Profile.ContextTokens,
                                current.value("max_output_tokens").toInt());
              Profile.ContextTokens = limits.ContextTokens;
              Profile.OutputTokens = limits.OutputTokens;
              Profile.Capabilities = current;
            } else {
              if (tokens <= Profile.OutputTokens)
                return;
              Profile.ContextTokens = tokens;
              Profile.Capabilities = caps;
            }
            Profile.applyModelRoute();
            if (Profile.ContextTokens == previous.ContextTokens &&
                Profile.OutputTokens == previous.OutputTokens &&
                Profile.Capabilities == previous.Capabilities)
              return;
            QString error;
            if (!saveSettings(error)) {
              Profile = previous;
              emit operationError(error);
              return;
            }
            discardInactiveCompactions(true);
            emit settingsChanged();
            emit runChanged();
          });
  lookup->start(profile, key, ModelMetadataLookup::Query::Context);
}

void HarnessController::cancelModelContext() {
  if (!ContextLookup)
    return;
  ContextLookup->cancel();
  ContextLookup->deleteLater();
  ContextLookup = nullptr;
}

bool HarnessController::configureAdvisor(const QString &server,
                                         const QString &model, bool automatic) {
  // Older clients only manage the consultation tool. Never transfer
  // permission to classify prompts to a replacement advisor.
  return configureAdvisorOptions(server, model, automatic,
                                 Profile.EffortAdvisor &&
                                     model.trimmed() == Profile.AdvisorModel);
}

bool HarnessController::configureAdvisorOptions(const QString &server,
                                                const QString &model,
                                                bool automatic, bool effort) {
  if (server != Profile.BaseUrl ||
      ((automatic || effort) && model.trimmed().isEmpty()) ||
      !WorkbenchAttachment.isEmpty()) {
    emit operationError(tr("Check the advisor request and try again."));
    return false;
  }
  const auto previous = Profile;
  Profile.AdvisorModel = model.trimmed();
  Profile.AutomaticAdvisor = automatic;
  Profile.EffortAdvisor = effort;
  QString error;
  if (!Profile.validate(error, automatic || effort) || !saveSettings(error)) {
    Profile = previous;
    emit operationError(error);
    return false;
  }
  emit settingsChanged();
  return true;
}

// A single explicit second opinion. Never route this through the worker:
// no tools, attachments, memory, previous_response_id or saved chat state.
void HarnessController::askAdvisor(const QString &requestId,
                                   const QString &server, const QString &model,
                                   const QString &text) {
  if (requestId.isEmpty() || AdvisorClient || server != Profile.BaseUrl ||
      text.trimmed().isEmpty()) {
    emit advisorResolved(requestId, {},
                         tr("Check the advisor request and try again."));
    return;
  }
  AdvisorRequest request;
  QString secret, error;
  if (!request.prepare(Profile, model, text, error) ||
      !readModelKey(secret, error)) {
    emit advisorResolved(requestId, {}, error);
    return;
  }
  const auto session = activeSession();
  request.Profile.bindConversation(session.ProjectId, session.Id);
  AdvisorId = requestId;
  auto *client = new ModelClient(this);
  AdvisorClient = client;
  connect(client, &ModelClient::finished, this,
          [this, client, requestId](const ModelTurn &turn) {
            client->deleteLater();
            if (AdvisorClient != client)
              return;
            AdvisorClient.clear();
            AdvisorId.clear();
            emit advisorResolved(requestId, turn.Text, advisorError(turn));
          });
  client->start(request.Profile, secret, request.Instructions, request.Input,
                {});
}
void HarnessController::cancelAdvisor(const QString &requestId) {
  if (!AdvisorClient || requestId != AdvisorId)
    return;
  auto *client = AdvisorClient.data();
  AdvisorClient.clear();
  AdvisorId.clear();
  client->cancel();
  client->deleteLater();
}

void HarnessController::testConnection(const QVariantMap &settings,
                                       const QString &key, bool clearKey) {
  if (TestClient)
    return;
  QString error, secret = key;
  auto profile = connectionProfile(settings, secret, clearKey, error);
  if (!profile) {
    ConnectionStatus = error;
    emit connectionChanged();
    return;
  }
  profile->OutputTokens = std::min(profile->OutputTokens,
                                   model_limits::kConnectionTestOutputTokens);
  // An unsaved key or login cannot share the saved account's preference.
  profile->ShareChatTokenField =
      key.isEmpty() && !clearKey &&
      (!profile->subscribed() || !profile->CredentialId.isEmpty());
  TestClient = new ModelClient(this);
  const auto probe = [this, secret](const ModelProfile &candidate) {
    TestClient->start(candidate, secret, "Reply briefly.",
                      {ProviderCodec::message("user", "Reply with OK.")}, {});
  };
  connect(TestClient, &ModelClient::finished, this,
          [this, candidate = *profile, probe,
           retriedProtocol = false](const ModelTurn &turn) mutable {
            if (turn.UnsupportedProtocol && !retriedProtocol &&
                candidate.tryAlternateProtocol()) {
              retriedProtocol = true;
              probe(candidate);
              return;
            }
            if (!turn.AlternateChatField.isEmpty() &&
                candidate.ChatTokenTrial.isEmpty()) {
              candidate.ChatTokenTrial = turn.AlternateChatField;
              probe(candidate);
              return;
            }
            ConnectionStatus =
                turn.Error.isEmpty()
                    ? tr("Connected · %1").arg(turn.Text.left(120))
                    : turn.Error;
            TestClient->deleteLater();
            TestClient.clear();
            emit connectionChanged();
          });
  ConnectionStatus = tr("Contacting the model.");
  emit connectionChanged();
  probe(*profile);
}
void HarnessController::cancelConnectionTest() {
  if (TestClient)
    TestClient->cancel();
}
QString HarnessController::resolveMcp() const {
  return McpPath.isEmpty() ? QString{} : findMcpExecutable(GuiPath, McpPath);
}
QJsonArray HarnessController::sharedMemoryFor(const Project &project) {
  QJsonArray shared;
  QString error;
  if (Sharing && Access == ToolAccess::Full)
    for (const auto &other : Projects)
      if (other.Id != project.Id)
        for (const auto &object : other.Objects) {
          bool match = false;
          for (const auto &own : project.Objects)
            if (own.Sha256 == object.Sha256)
              match = true;
          if (!match)
            continue;
          QJsonArray records;
          if (!MemoryStore::read(other, object.Id, records, error)) {
            emit notice(error);
            continue;
          }
          for (const auto &record : records) {
            auto entry = record.toObject();
            entry["sha256"] = object.Sha256;
            entry["sourceProject"] = other.Name;
            shared.append(entry);
          }
        }
  return shared;
}
bool HarnessController::sendRequest(const QString &objectId) {
  return submitRequest(objectId, "queue");
}
ResearchRuntime *HarnessController::chatRuntime(bool side) const {
  if (!side)
    return Runtimes.value(activeSession());
  auto *chat = sideChat();
  return chat ? chat->chatRuntime() : nullptr;
}

void HarnessController::discardInactiveCompactions(bool all) {
  const auto *main = chatRuntime(false);
  const auto *side = sideChat();
  for (auto *runtime : std::as_const(Runtimes))
    if (all || runtime != main)
      runtime->discardCompaction();
  for (auto *chat : std::as_const(SideChats))
    if (all || chat != side)
      chat->chatRuntime()->discardCompaction();
}

bool HarnessController::manageCompaction(bool side, const QString &runId,
                                         const QString &action) {
  auto *runtime = chatRuntime(side);
  if (!runtime || runId.isEmpty() || runId != runtime->runId())
    return false;
  // A command typed during generation can reach the CLI after the reply
  // finishes. A stale request to wait is never permission to send a POST.
  if (action == "defer")
    return runtime->running() && compactSession(side);
  if (action == "cancel")
    return runtime->discardCompaction();
  if (action == "confirm" && runtime->awaitingConfirmation()) {
    runtime->discardCompaction();
    return compactSession(side);
  }
  const auto *project = findProject(ActiveId);
  if (action != "prepare" || !project || !project->Objects.isEmpty() ||
      !WorkbenchAttachment.isEmpty() || busy() || reviewBusy() ||
      (side ? !sideChat()->pendingInputs().isEmpty()
            : !pendingInputs().isEmpty() ||
                  Goals.value(activeSession()).Status == "active"))
    return false;
  QString key, error;
  if (!readModelKey(key, error)) {
    emit operationError(error);
    return false;
  }
  return runtime->prepareSummary(chatModel(side), key);
}

bool HarnessController::compactSession(bool side) {
  return startCompaction(side, {});
}

bool HarnessController::startCompaction(bool side,
                                        const QJsonObject &selection) {
  const auto session = activeSession();
  const auto *project = findProject(session.ProjectId);
  auto *chat = side ? sideChat() : nullptr;
  auto *runtime = chatRuntime(side);
  const bool unavailable =
      side ? !chat || chat->reviewPending() || !chat->pendingInputs().isEmpty()
           : (runtime && runtime->reviewPending()) ||
                 Goals.value(session).Status == "active" ||
                 !pendingInputs().isEmpty();
  const bool eligible =
      project && project->Objects.isEmpty() && WorkbenchAttachment.isEmpty() &&
      !WritingProjects.contains(session.ProjectId) && !busy() && !unavailable;
  if (selection.isEmpty() && eligible && runtime && runtime->running() &&
      runtime->deferCompaction())
    return true;
  if (!eligible ||
      (runtime && (runtime->running() || runtime->awaitingConfirmation()))) {
    emit operationError(QCoreApplication::translate(
        "neverd::harness::ResearchRuntime",
        "Compaction requires an idle text conversation."));
    return false;
  }
  QString key, error;
  const auto profile = chatModel(side);
  if (!profile.validate(error) || !readModelKey(key, error)) {
    emit operationError(error);
    return false;
  }
  foregroundStarted();
  if (chat) {
    if (chat->compact(profile, key, error, selection))
      return true;
  } else {
    // No synthetic user turn or assistant placeholder: only context.json
    // changes. Keep the normal busy/cancel and input queue plumbing.
    runtime = ensureRuntime(session);
    runtime->disconnect(this);
    connect(runtime, &ResearchRuntime::changed, this, [this, session] {
      if (session == activeSession())
        emit runChanged();
    });
    connect(runtime, &ResearchRuntime::finished, this,
            [this, session](const QString &result, const QString &issue,
                            bool cancelled) {
              if (!cancelled && !issue.isEmpty())
                emit operationError(issue);
              else if (!cancelled && session == activeSession())
                emit notice(result);
              emit workspaceChanged();
              scheduleMemory();
              QTimer::singleShot(
                  0, this, [this, session] { dispatchQueuedInput(session); });
            });
    if (runtime->compact(*project, profile, key, session.Id, false, error,
                         selection)) {
      emit workspaceChanged();
      return true;
    }
  }
  emit operationError(error);
  scheduleMemory();
  return false;
}
bool HarnessController::beginRequest(const SessionKey &session,
                                     const QString &prompt,
                                     const QString &objectId, bool goalRound,
                                     const QJsonObject &input,
                                     const ReplyRevision *revision) {
  const auto *project = findProject(session.ProjectId);
  const auto *existing = Runtimes.value(session);
  if (!project || WritingProjects.contains(session.ProjectId) ||
      (existing && (existing->running() || existing->reviewPending())))
    return false;
  if (!objectId.isEmpty() && !findObject(*project, objectId))
    return false;
  QString error, key;
  if (!input.isEmpty() && !EvidenceStore::validateBindings(
                              *project, input["context"].toArray(), error)) {
    emit operationError(error);
    return false;
  }
  const auto profile = effectiveModel(session);
  if (!profile.validate(error) ||
      !images::ready(*project, profile, input["context"].toArray(), error) ||
      !readModelKey(key, error)) {
    emit operationError(error);
    return false;
  }
  const auto goalId = goalRound ? Goals.value(session).Id : QString{};
  const auto messageId = QUuid::createUuid().toString(QUuid::WithoutBraces);
  auto conversation =
      revision ? revision->Conversation : Conversations.value(session);
  auto messages = conversation["messages"].toArray();
  const bool firstQuestion = !revision && messages.isEmpty();
  if (!input.isEmpty()) {
    const auto captured = ConversationInput::fromJson(input, error);
    if (!captured) {
      emit operationError(error);
      return false;
    }
    messages.append(captured->message());
    auto pending = conversation["pendingInputs"].toArray();
    pending.removeFirst();
    conversation["pendingInputs"] = pending;
  }
  if (goalRound && Goals.value(session).Rounds == 0)
    messages.append(QJsonObject{
        {"id", QUuid::createUuid().toString(QUuid::WithoutBraces)},
        {"role", "user"},
        {"text", Goals.value(session).Objective},
        {"status", "saved"},
        {"objectId", ""},
        {"goalId", goalId},
        {"createdAt",
         QDateTime::currentDateTimeUtc().toString(Qt::ISODateWithMs)}});
  messages.append(QJsonObject{
      {"id", messageId},
      {"role", "assistant"},
      {"text", ""},
      {"status", "running"},
      {"objectId", objectId},
      {"goalId", goalId},
      {"goalRound", goalRound ? Goals.value(session).Rounds + 1 : 0},
      {"createdAt",
       QDateTime::currentDateTimeUtc().toString(Qt::ISODateWithMs)}});
  if (revision)
    revision->appendUpdates(messages);
  conversation["messages"] = messages;
  if (!commitConversation(session, conversation, revision != nullptr))
    return false;
  auto *runtime = ensureRuntime(session);
  runtime->disconnect(this);
  connect(runtime, &ResearchRuntime::memorySource, this,
          [this, session](const QJsonObject &source, const QJsonObject &reads) {
            queueMemory(session.ProjectId, source, reads);
          });
  connect(runtime, &ResearchRuntime::artifactsChanged, this,
          &HarnessController::reviewChanged);
  connect(runtime, &ResearchRuntime::executionRow, this,
          [this, session](const QString &runId, qsizetype index,
                          const QJsonObject &record) {
            if (session == activeSession())
              emit executionRow(runId, index, record);
          });
  connect(runtime, &ResearchRuntime::changed, this, [this, session, goalId] {
    if (!goalId.isEmpty())
      goalRunChanged(session, goalId);
    if (session == activeSession())
      emit runChanged();
  });
  connect(runtime, &ResearchRuntime::textDelta, this,
          [this, session, messageId](const QString &text) {
            updateAnswer(session, messageId, text, "running", true);
          });
  connect(runtime, &ResearchRuntime::steeringApplied, this,
          [this, session](const QString &inputId) {
            auto value = Conversations.value(session);
            auto messages = value["messages"].toArray();
            for (qsizetype i = 0; i < messages.size(); ++i) {
              auto message = messages[i].toObject();
              if (message["id"] == inputId) {
                message["status"] = "saved";
                messages[i] = message;
              }
            }
            value["messages"] = messages;
            commitConversation(session, value);
          });
  connect(runtime, &ResearchRuntime::finished, this,
          [this, runtime, session, messageId,
           goalId](const QString &text, const QString &error, bool cancelled) {
            auto current = Conversations.value(session);
            runtime->finishInputs(current);
            // Publish one final revision, not an intermediate running
            // transcript after the context has already committed.
            Conversations[session] = current;
            QString display = text;
            if (!error.isEmpty()) {
              const auto conversation = Conversations.value(session);
              if (display.isEmpty())
                for (const auto &entry : conversation["messages"].toArray())
                  if (entry.toObject()["id"] == messageId)
                    display = entry.toObject()["text"].toString();
              if (!display.isEmpty())
                display += "\n\n";
              display += error;
            }
            const auto reviewError = runtime->reviewError();
            auto interruption = error.isEmpty() ? reviewError : error;
            if ((cancelled || !interruption.isEmpty()) &&
                (runtime->resultStatus() != "interrupted" ||
                 !current["pendingInputs"].toArray().isEmpty()))
              Conversations[session]["queuePaused"] = true;
            updateAnswer(session, messageId, display, runtime->resultStatus(),
                         false,
                         runtime->turnUsage(current["messages"].toArray()));
            QString storageError;
            const auto *target = findProject(session.ProjectId);
            if (target && !ProjectStore::saveConversation(
                              *target, Conversations.value(session),
                              storageError, session.Id)) {
              runtime->markSavePending(Conversations[session]);
              interruption = storageError;
              emit operationError(storageError);
            }
            if (auto *work = sharedWork(session)) {
              const auto phase = storageError.isEmpty()
                                     ? runtime->resultStatus()
                                     : QStringLiteral("save_pending");
              work->finish(runtime->runId(), phase);
            }
            DirtyRuns.remove(session);
            if (session == activeSession()) {
              emit conversationChanged();
              emit messagesChanged();
            }
            emit workspaceChanged();
            if (session == activeSession())
              emit runChanged();
            if (session.ProjectId == ActiveId)
              refreshFiles();
            if (!goalId.isEmpty())
              goalRunFinished(session, goalId, interruption, cancelled);
            emit runFinished(session.ProjectId, text,
                             error.isEmpty() ? storageError : error, cancelled,
                             reviewError);
            if (session == activeSession() && interruption.isEmpty() &&
                !cancelled && runtime->previewDue())
              manageCompaction(false, runtime->runId(), "prepare");
            scheduleMemory();
            if (!cancelled && interruption.isEmpty())
              QTimer::singleShot(
                  0, this, [this, session] { dispatchQueuedInput(session); });
          });
  const auto shared = revision ? QJsonArray{} : sharedMemoryFor(*project);
  ResearchRunOptions options;
  options.SessionId = session.Id;
  options.Images = images::references(input["context"].toArray());
  options.OutputSchema = HeadlessOutputSchema;
  options.UseAnalysisRole = UseAnalysisRole;
  options.Instructions = resolvedPrompt(*project, session.Id);
  options.Access =
      input["textRecovery"].toBool() ? ToolAccess::ChatOnly : Access;
  options.EagerTools = EagerTools;
  options.ReviewAllGaps = ReviewAllGaps;
  options.UserPrompt = goalRound ? Goals.value(session).Objective
                                 : input["text"].toString(prompt);
  options.UseMemory = UseMemory;
  options.GenerateMemory = GenerateMemory;
  if (revision)
    revision->configure(options);
  options.GuiAttachment = WorkbenchAttachment;
  options.ToolHome = DataDirectory;
  options.WorkerPath = resolveWorker();
  options.ImportObject = objectImportFor(session);
  options.ForkThread = threadForkFor(session);
  options.Work = sharedWork(session);
  if (auto *channel = Channels.value(session.ProjectId))
    options.PeerAgent = channel->agentFor(session.Id);
  if (goalRound) {
    const auto &goal = Goals[session];
    options.Budget = GoalBudgets.value(session);
    // A queued human request pauses the goal but lets the answer finish.
    // It must not trigger another paid request in the meantime.
    options.CanReviewGoal = [this, session, goalId, round = goal.Rounds + 1] {
      const auto current = Goals.value(session);
      return current.Id == goalId && current.Rounds == round &&
             current.Status == "active";
    };
    options.Goal = {{"id", goal.Id},
                    {"objective", goal.Objective},
                    {"summary", goal.Summary},
                    {"nextStep", goal.NextStep},
                    {"previousEvidence", goal.Evidence},
                    {"reviewCount", goal.ReviewCount},
                    {"round", goal.Rounds + 1}};
  }
  foregroundStarted();
  if (!runtime->start(*project, profile, key, resolveMcp(), prompt, objectId,
                      shared, error, options)) {
    updateAnswer(session, messageId, error, "failed", false);
    emit operationError(error);
    return false;
  }
  conversation = Conversations.value(session);
  messages = conversation["messages"].toArray();
  for (qsizetype i = 0; i < messages.size(); ++i) {
    auto message = messages[i].toObject();
    if (message["id"] == messageId) {
      message["runId"] = runtime->runId();
      messages[i] = message;
    }
  }
  conversation["messages"] = messages;
  if (!commitConversation(session, conversation)) {
    runtime->cancel();
    return false;
  }
  if (AutomaticTitles && firstQuestion &&
      !conversation.contains("customTitle")) {
    requestConversationTitle(
        *runtime, profile, key, options.UserPrompt,
        [this, session](const QString &title) {
          // The active chat, its draft and the answer may
          // all have changed.
          const auto *target = findProject(session.ProjectId);
          auto current = Conversations.find(session);
          if (!target || current == Conversations.end() ||
              current.value().contains("customTitle"))
            return;
          auto updated = current.value();
          updated["generatedTitle"] = title;
          QString error;
          if (!ProjectStore::saveConversation(
                  *target,
                  ResearchRuntime::autosave(updated, Runtimes.value(session)),
                  error, session.Id)) {
            emit notice(error);
            return;
          }
          current.value() = updated;
          emit workspaceChanged();
        });
  }
  emit workspaceChanged();
  if (session == activeSession()) {
    emit messagesChanged();
    emit runChanged();
  }
  return true;
}
void HarnessController::updateAnswer(const SessionKey &session,
                                     const QString &messageId,
                                     const QString &text, const QString &status,
                                     bool append,
                                     const QJsonObject &turnUsage) {
  auto conversation = Conversations.value(session);
  bool firstChunk = false;
  auto messages = conversation["messages"].toArray();
  for (qsizetype i = 0; i < messages.size(); ++i) {
    auto message = messages[i].toObject();
    if (message["id"] != messageId)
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
  conversation["messages"] = messages;
  const bool recoveredImages =
      status == "failed" && images::restoreFailedInput(conversation, messageId);
  Conversations[session] = conversation;
  if (session == activeSession()) {
    if (recoveredImages)
      emit conversationChanged();
    if (firstChunk)
      emit messagesChanged();
    else if (!StreamTimer.isActive())
      StreamTimer.start();
  }
  DirtyRuns.insert(session);
  if (!RunSaveTimer.isActive())
    RunSaveTimer.start();
}
void HarnessController::cancelRun() {
  setQueuePaused(activeSession(), true);
  pauseSessionGoal(activeSession());
  if (auto *runtime = Runtimes.value(activeSession()))
    runtime->cancel();
}
} // namespace neverd::harness
