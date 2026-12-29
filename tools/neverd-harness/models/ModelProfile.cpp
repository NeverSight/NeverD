//===- ModelProfile.cpp - Model endpoint and run policy -------------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// Normalize API roots once, validate settings and capture provider identity.
//===----------------------------------------------------------------------===//

#include "ModelProfile.h"

#include "ModelDefaults.h"

#include <QCoreApplication>
#include <QCryptographicHash>
#include <QDir>
#include <QHash>
#include <QHostAddress>
#include <QJsonArray>
#include <QJsonDocument>
#include <QRegularExpression>
#include <QSettings>
#include <QStringView>
#include <QUuid>
#include <algorithm>
#include <cmath>
#include <limits>
#include <utility>

namespace neverd::harness {
namespace {
struct Text {
  Q_DECLARE_TR_FUNCTIONS(neverd::harness::ModelProfile)
};
bool knownEffort(QStringView level) {
  return level == u"low" || level == u"medium" || level == u"high" ||
         level == u"xhigh" || level == u"max";
}
bool morphDeepSeekResponses(const ModelProfile &profile) {
  const auto url = profile.endpoint();
  return profile.Protocol == ModelProtocol::Responses &&
         ModelProfile::sameServer(profile.BaseUrl,
                                  "https://api.morphllm.com") &&
         url.path() == "/v1/responses" &&
         modelDefaults(profile.Model, url).DeepSeekFamily;
}
// Reasoning and visible text share the output window. Only opt out on
// routes with a known wire contract, never by model name or owner alone.
bool disableTextThinking(ModelProfile &profile) {
  if (profile.officialDeepSeek())
    profile.ReasoningEffort = "off";
  else if (morphDeepSeekResponses(profile))
    profile.ReasoningEffort = "none";
  else
    return false;
  return true;
}
// Some model lists omit effort metadata. Use the common low/medium/high
// subset only on verified routes, never by model family or alias alone.
bool knownEffortLevels(const ModelProfile &profile) {
  const auto url = profile.endpoint();
  const auto &model = profile.Model;
  if (model == "morph-dsv41flash-1214" && morphDeepSeekResponses(profile))
    return true;
  if (profile.Protocol == ModelProtocol::Messages)
    return ModelProfile::sameServer(profile.BaseUrl,
                                    "https://api.anthropic.com") &&
           url.path() == "/v1/messages" &&
           (model == "claude-opus-4-6" || model == "claude-sonnet-4-6" ||
            model == "claude-opus-4-7" || model == "claude-opus-4-8" ||
            model == "claude-opus-5" || model == "claude-sonnet-5" ||
            model == "claude-opus-5-5" || model == "claude-haiku-5-5" ||
            model == "claude-sonnet-5-5");
  return ModelProfile::sameServer(profile.BaseUrl, "https://api.openai.com") &&
         (url.path() == "/v1/responses" ||
          url.path() == "/v1/chat/completions") &&
         (model == "gpt-5.2" || model == "gpt-5.4" || model == "gpt-5.5" ||
          model == "gpt-6.3-astra" ||
          (model == "gpt-5.3-codex" &&
           profile.Protocol == ModelProtocol::Responses));
}
bool deepSeekId(const QString &model) {
  return model.startsWith("deepseek-", Qt::CaseInsensitive) ||
         model.startsWith("deepseek/deepseek-", Qt::CaseInsensitive);
}

// A numeric output limit says nothing about the parameter name. Some
// compatible catalogs explicitly advertise the accepted request keys.
QString declaredChatField(const QJsonObject &entry) {
  const auto parameters = entry["supported_parameters"].toArray();
  const bool legacy = parameters.contains("max_tokens");
  const bool modern = parameters.contains("max_completion_tokens");
  if (legacy == modern)
    return {};
  return legacy ? QStringLiteral("max_tokens")
                : QStringLiteral("max_completion_tokens");
}

bool legacyChatEndpoint(const QUrl &url) {
  if (url.scheme() != "https" || url.port(443) != 443)
    return false;
  const auto host = url.host();
  return host == "api.together.ai" || host == "api.together.xyz" ||
         host == "api.z.ai" || host == "open.bigmodel.cn" ||
         host == "integrate.api.nvidia.com" || host == "llm.chutes.ai";
}
} // namespace

static QString protocolId(ModelProtocol protocol) {
  switch (protocol) {
  case ModelProtocol::Responses:
    return "responses";
  case ModelProtocol::Messages:
    return "messages";
  case ModelProtocol::ChatCompletions:
    return "chat-completions";
  }
  Q_UNREACHABLE();
}

QString ModelProfile::protocolName() const { return protocolId(Protocol); }

namespace {
// Catalogs can name a wire format, never an origin, custom path or key.
std::optional<ModelProtocol> catalogProtocol(const QString &value) {
  const auto id = value.trimmed().toLower();
  if (id == "responses" || id == "openai-response" ||
      id == "openai-responses" || id == "/v1/responses")
    return ModelProtocol::Responses;
  if (id == "messages" || id == "anthropic" || id == "anthropic-messages" ||
      id == "/v1/messages")
    return ModelProtocol::Messages;
  if (id == "chat-completions" || id == "openai" || id == "chat/completions" ||
      id == "/v1/chat/completions")
    return ModelProtocol::ChatCompletions;
  return std::nullopt;
}

ModelProtocol preferredProtocol(const QString &model, ModelProtocol fallback) {
  const auto id = model.section('/', -1).trimmed().toLower();
  if (id.startsWith("gpt-5") || id.startsWith("gpt-6"))
    return ModelProtocol::Responses;
  if (id.startsWith("claude-"))
    return ModelProtocol::Messages;
  if (id.startsWith("deepseek-"))
    return ModelProtocol::ChatCompletions;
  return fallback;
}

QString protocolKey(const ModelProfile &profile) {
  // A new catalog recommendation must not be masked by an older success.
  const QJsonArray route{profile.modelsEndpoint().toString(),
                         profile.CredentialId, profile.Model,
                         profile.Capabilities.value("recommended_api")};
  return QString::fromLatin1(
      QCryptographicHash::hash(
          QJsonDocument(route).toJson(QJsonDocument::Compact),
          QCryptographicHash::Sha256)
          .toHex());
}

QString protocolFile(const QString &home) {
  return QDir(home).filePath("model-protocols.ini");
}

// The selected catalog entry takes precedence. For typed IDs, including
// /advisor, support the exact chat routes published by
// https://opencode.ai/inference/go/v1/models without a lookup at dispatch.
// Do not infer a protocol from a vendor, family or model prefix.
std::optional<ModelProtocol> goProtocol(const QString &model,
                                        const QJsonObject &caps) {
  const auto declared = caps["openCodeApi"].toString();
  if (declared == "chat-completions")
    return ModelProtocol::ChatCompletions;
  if (declared == "responses")
    return ModelProtocol::Responses;
  if (declared == "messages")
    return ModelProtocol::Messages;
  static constexpr std::pair<QStringView, ModelProtocol> routes[]{
      {u"beam-contributor", ModelProtocol::ChatCompletions},
      {u"claude-haiku-5-5", ModelProtocol::Messages},
      {u"deepseek-v4-pro", ModelProtocol::ChatCompletions},
      {u"deepseek-v4.1-flash", ModelProtocol::ChatCompletions},
      {u"deepseek-v4.1-flash-fast", ModelProtocol::ChatCompletions},
      {u"glm-5.3", ModelProtocol::ChatCompletions},
      {u"glm-5.3-fast", ModelProtocol::ChatCompletions},
      {u"glm-5.3-flash", ModelProtocol::ChatCompletions},
      {u"glm-5.4", ModelProtocol::ChatCompletions},
      {u"gpt-5.6-luna", ModelProtocol::Responses},
      {u"gpt-6-luna", ModelProtocol::Responses},
      {u"grok-4.7", ModelProtocol::Responses},
      {u"hy4", ModelProtocol::ChatCompletions},
      {u"hy4-flash", ModelProtocol::ChatCompletions},
      {u"iceman-contributor-free", ModelProtocol::ChatCompletions},
      {u"kimi-k3", ModelProtocol::ChatCompletions},
      {u"kimi-k3.1-pro", ModelProtocol::ChatCompletions},
      {u"kimi-k3.1-pro-fast", ModelProtocol::ChatCompletions},
      {u"kimi-k3.2-flash", ModelProtocol::ChatCompletions},
      {u"longcat-2.5", ModelProtocol::ChatCompletions},
      {u"mimo-v2.6-flash", ModelProtocol::ChatCompletions},
      {u"mimo-v2.6-pro", ModelProtocol::ChatCompletions},
      {u"minimax-m3", ModelProtocol::Messages},
      {u"minimax-m3.1-flash", ModelProtocol::ChatCompletions},
      {u"minimax-m4", ModelProtocol::ChatCompletions},
      {u"muse-ember-1.1", ModelProtocol::Responses},
      {u"qwen3.7-plus", ModelProtocol::Messages},
      {u"qwen3.8-flash", ModelProtocol::Messages},
      {u"qwen3.8-max", ModelProtocol::Messages},
      {u"qwen4-max", ModelProtocol::Messages},
      {u"step-5", ModelProtocol::ChatCompletions},
      {u"subq-savant-1.4", ModelProtocol::Responses},
      {u"subq-savant-1.5", ModelProtocol::Responses},
  };
  for (const auto &[id, route] : routes)
    if (id == model)
      return route;
  return std::nullopt;
}

QString endpointSuffix(ModelProtocol protocol) {
  return protocol == ModelProtocol::Responses  ? "/responses"
         : protocol == ModelProtocol::Messages ? "/messages"
                                               : "/chat/completions";
}

QString explicitEndpoint(const QString &path) {
  for (auto route : {ModelProtocol::Responses, ModelProtocol::Messages,
                     ModelProtocol::ChatCompletions}) {
    const auto suffix = endpointSuffix(route);
    if (path.endsWith(suffix))
      return suffix;
  }
  return {};
}
} // namespace

ModelProfile ModelProfile::subscriptionDefaults(Subscription provider) {
  ModelProfile profile;
  profile.Plan = provider;
  switch (provider) {
  case Subscription::Grok:
    profile.BaseUrl = model_limits::kGrokApi;
    profile.Model = model_limits::kGrokModel;
    profile.Capabilities = QJsonObject{
        {"effort", QJsonObject{{"supported_levels",
                                QJsonArray{"low", "medium", "high", "xhigh"}},
                               {"default_level", "high"}}}};
    break;
  case Subscription::OpenCodeGo:
    profile.BaseUrl = model_limits::kOpenCodeApi;
    profile.Model = model_limits::kOpenCodeModel;
    profile.CompletionTokenField = "max_tokens";
    profile.applyModelRoute();
    break;
  case Subscription::None:
    return profile;
  }
  const auto limits = modelDefaults(profile.Model, QUrl(profile.BaseUrl));
  profile.UseModelDefaults = limits.Known;
  profile.ContextTokens = limits.ContextTokens;
  profile.OutputTokens = limits.OutputTokens;
  return profile;
}

void ModelProfile::bindConversation(const QString &project,
                                    const QString &session) {
  if (Plan != Subscription::OpenCodeGo || session.isEmpty())
    return;
  const auto identity = QJsonDocument(QJsonArray{project, session})
                            .toJson(QJsonDocument::Compact);
  OpenCodeSession =
      "ses_" + QString::fromLatin1(QCryptographicHash::hash(
                                       identity, QCryptographicHash::Sha256)
                                       .toHex());
}

void ModelProfile::applyModelRoute() {
  if (Plan == Subscription::OpenCodeGo) {
    if (const auto route = goProtocol(Model, Capabilities))
      Protocol = *route;
    return;
  }
  if (!ProtocolDefault || subscribed())
    return;
  const auto supported = Capabilities.value("supported_protocols").toArray();
  const auto allowed = [&](ModelProtocol protocol) {
    return supported.isEmpty() || supported.contains(protocolId(protocol));
  };
  Protocol = *ProtocolDefault;
  if (Model.isEmpty())
    return;
  if (!ProtocolHome.isEmpty()) {
    const QSettings cache(protocolFile(ProtocolHome), QSettings::IniFormat);
    const auto hit =
        catalogProtocol(cache.value(protocolKey(*this)).toString());
    if (hit && allowed(*hit)) {
      Protocol = *hit;
      return;
    }
  }
  const auto hint =
      catalogProtocol(Capabilities.value("recommended_api").toString());
  if (hint && allowed(*hint)) {
    Protocol = *hint;
    return;
  }
  for (auto candidate : {preferredProtocol(Model, *ProtocolDefault),
                         *ProtocolDefault, ModelProtocol::ChatCompletions,
                         ModelProtocol::Responses, ModelProtocol::Messages}) {
    if (allowed(candidate)) {
      Protocol = candidate;
      return;
    }
  }
}

bool ModelProfile::tryAlternateProtocol() {
  if (!ProtocolDefault || subscribed())
    return false;
  const auto supported = Capabilities.value("supported_protocols").toArray();
  for (auto candidate : {*ProtocolDefault, ModelProtocol::ChatCompletions,
                         ModelProtocol::Responses, ModelProtocol::Messages}) {
    if (candidate == Protocol)
      continue;
    // Without a declaration only try the user's default or Chat.
    const bool allowed = supported.isEmpty()
                             ? candidate == *ProtocolDefault ||
                                   candidate == ModelProtocol::ChatCompletions
                             : supported.contains(protocolId(candidate));
    if (!allowed)
      continue;
    Protocol = candidate;
    ChatTokenTrial.clear();
    return true;
  }
  return false;
}

void ModelProfile::confirmProtocol() const {
  if (!ProtocolDefault || subscribed() || ProtocolHome.isEmpty() ||
      Model.isEmpty())
    return;
  QSettings cache(protocolFile(ProtocolHome), QSettings::IniFormat);
  const auto key = protocolKey(*this);
  if (cache.value(key).toString() != protocolName())
    cache.setValue(key, protocolName());
}

bool ModelProfile::isSubscriptionEndpoint() const {
  return (Plan == Subscription::Grok && BaseUrl == model_limits::kGrokApi &&
          Protocol == ModelProtocol::Responses) ||
         (Plan == Subscription::OpenCodeGo &&
          BaseUrl == model_limits::kOpenCodeApi);
}

QUrl ModelProfile::endpoint() const {
  QUrl result(BaseUrl.trimmed(), QUrl::StrictMode);
  QString path = result.path();
  if (Plan == Subscription::OpenCodeGo)
    path += Protocol == ModelProtocol::Messages ? "/anthropic" : "/openai";
  while (path.endsWith('/'))
    path.chop(1);
  const auto suffix = endpointSuffix(Protocol);
  if (ProtocolDefault) {
    // Preserve the gateway prefix even for a complete endpoint without /v1.
    const auto configured = explicitEndpoint(path);
    if (!configured.isEmpty())
      path = path.chopped(configured.size()) + suffix;
  }
  if (!path.endsWith(suffix)) {
    if (!path.endsWith("/v1"))
      path += "/v1";
    path += suffix;
  }
  result.setPath(path);
  return result;
}

QUrl ModelProfile::modelsEndpoint() const {
  if (Plan == Subscription::OpenCodeGo)
    return QUrl(BaseUrl + "/v1/models");
  auto url = endpoint();
  url.setPath(url.path().chopped(endpointSuffix(Protocol).size()) + "/models");
  return url;
}

QJsonObject ModelProfile::capabilities(const QJsonObject &entry) {
  QJsonObject result;
  if (entry["supports_images"].isBool())
    result["supports_images"] = entry["supports_images"];
  else {
    auto inputs = entry["input_modalities"].toArray();
    if (inputs.isEmpty())
      inputs = entry["architecture"].toObject()["input_modalities"].toArray();
    if (!inputs.isEmpty())
      result["supports_images"] = inputs.contains("image");
  }
  const auto api = entry["openCodeApi"];
  if (api == "responses" || api == "chat-completions" || api == "messages")
    result["openCodeApi"] = api;
  QJsonArray protocols;
  for (const auto *key : {"supported_protocols", "supported_endpoints",
                          "supported_endpoint_types"}) {
    for (const auto &value : entry[key].toArray()) {
      const auto route = catalogProtocol(value.toString());
      if (route && !protocols.contains(protocolId(*route)))
        protocols.append(protocolId(*route));
    }
  }
  if (!protocols.isEmpty())
    result["supported_protocols"] = protocols;
  if (const auto route = catalogProtocol(entry["recommended_api"].toString()))
    result["recommended_api"] = protocolId(*route);
  // A gateway may publish a private alias for a DeepSeek model. Use the
  // declared owner for queue recognition only, not for wire defaults.
  if (entry["owned_by"].toString().compare("deepseek", Qt::CaseInsensitive) ==
      0)
    result["owned_by"] = "deepseek";
  int limit = 0;
  const auto provider = entry["top_provider"].toObject();
  for (const auto *field :
       {"max_output_tokens", "max_completion_tokens", "outputTokenLimit"}) {
    for (const int value : {entry[field].toInt(), provider[field].toInt()})
      if (value > 0)
        limit = limit ? std::min(limit, value) : value;
  }
  if (limit)
    result["max_output_tokens"] = limit;
  if (const auto field = declaredChatField(entry); !field.isEmpty())
    result["supported_parameters"] = QJsonArray{field};
  // A declaration is scoped to this model and protocol. Do not synthesize
  // native capabilities for a proxy from the name or owner of its model.
  const auto messages =
      entry["api_capabilities"].toObject()["anthropic_messages"].toObject();
  QJsonObject declared;
  const auto system = messages["system_prompt_update"];
  const auto tools = messages["tool_update"];
  if (system == "leading-only" || system == "in-history")
    declared["system_prompt_update"] = system;
  if (tools == "leading-only" || tools == "addition-only")
    declared["tool_update"] = tools;
  if (!declared.isEmpty())
    result["api_capabilities"] = QJsonObject{{"anthropic_messages", declared}};
  const auto effort = entry["effort"].toObject();
  QJsonArray levels;
  for (const auto &level : effort["supported_levels"].toArray()) {
    if (knownEffort(level.toString()) && !levels.contains(level))
      levels.append(level);
  }
  if (!levels.isEmpty()) {
    QJsonObject options{{"supported_levels", levels}};
    if (levels.contains(effort["default_level"]))
      options["default_level"] = effort["default_level"];
    result["effort"] = options;
  }
  return result;
}

bool ModelProfile::officialDeepSeek() const {
  return isDeepSeekServer(endpoint());
}
// Only the native endpoint aliases these levels. A gateway serving a
// DeepSeek model can expose a distinct xhigh level.
QString ModelProfile::deepSeekEffort() const {
  return ReasoningEffort == "medium" || ReasoningEffort == "xhigh"
             ? QStringLiteral("high")
             : ReasoningEffort;
}
bool ModelProfile::deepSeekFamily() const {
  return officialDeepSeek() || deepSeekId(Model) ||
         Capabilities["owned_by"] == "deepseek" ||
         modelDefaults(Model, QUrl(BaseUrl)).DeepSeekFamily;
}

bool ModelProfile::deepSeekChat() const {
  return Protocol == ModelProtocol::ChatCompletions &&
         (officialDeepSeek() || deepSeekId(Model));
}

namespace {
// Like chat cooldowns, a confirmed spelling is local to this event loop.
// Keep models and accounts on the same gateway independent. Changing the
// selected field must also give that preference its own first request.
using ChatRoute = QPair<QPair<QUrl, QString>, QPair<QString, QString>>;
thread_local QHash<ChatRoute, QString> ConfirmedChatFields;
ChatRoute chatRoute(const ModelProfile &profile) {
  return {{profile.endpoint(), profile.CredentialId},
          {profile.Model, profile.CompletionTokenField}};
}
} // namespace

QString ModelProfile::chatTokenField() const {
  if (!ChatTokenTrial.isEmpty())
    return ChatTokenTrial;
  if (ShareChatTokenField && !ConfirmedChatFields.isEmpty()) {
    const auto it = ConfirmedChatFields.constFind(chatRoute(*this));
    if (it != ConfirmedChatFields.cend())
      return *it;
  }
  if (CompletionTokenField != "auto")
    return CompletionTokenField;
  if (const auto field = declaredChatField(Capabilities); !field.isEmpty())
    return field;
  return deepSeekChat() || legacyChatEndpoint(endpoint())
             ? "max_tokens"
             : "max_completion_tokens";
}

void ModelProfile::confirmChatTokenField() const {
  if (ShareChatTokenField && !ChatTokenTrial.isEmpty())
    ConfirmedChatFields.insert(chatRoute(*this), ChatTokenTrial);
}

int ModelProfile::chatOutputLimit() const {
  return std::min(OutputTokens,
                  Capabilities["max_output_tokens"].toInt(OutputTokens));
}

void ModelProfile::useAdvisorModel(const QString &model) {
  if (model.trimmed() != Model) {
    Model = model.trimmed();
    ChatTokenTrial.clear();
    Capabilities = {};
    ReasoningEffort.clear();
    const auto defaults = modelDefaults(Model, QUrl(BaseUrl));
    if (defaults.Known) {
      ContextTokens = defaults.ContextTokens;
      OutputTokens = std::min(OutputTokens, defaults.OutputTokens);
    }
    applyModelRoute();
  }
  AutomaticAdvisor = false;
  EffortAdvisor = false;
  AdvisorModel.clear();
}

bool ModelProfile::useTightTextEffort() {
  return ReasoningEffort.isEmpty() &&
         chatOutputLimit() <= model_limits::kTightTextOutputTokens &&
         disableTextThinking(*this);
}

QString ModelProfile::useAutomaticEffort(EffortTask task, bool compactedText) {
  if (!ReasoningEffort.isEmpty())
    return ReasoningEffort;
  const auto levels =
      Capabilities["effort"].toObject()["supported_levels"].toArray();
  const bool deepSeek = officialDeepSeek();
  // Only an explicit user request may reach beyond the ordinary ladder.
  // Without metadata, stay within the verified route's common subset.
  if (task == EffortTask::Deep) {
    if (levels.isEmpty())
      useAutomaticEffort(EffortTask::Analysis);
    else
      for (const auto *level : {"max", "xhigh", "high", "medium", "low"})
        if (levels.contains(level)) {
          ReasoningEffort = level;
          if (deepSeek)
            ReasoningEffort = deepSeekEffort();
          break;
        }
    return "max";
  }
  const QString preferred = task == EffortTask::Quick ? "low"
                            : task == EffortTask::Analysis || deepSeek
                                ? "high"
                                : "medium";

  // Protect the first visible answer rather than waiting for an empty
  // completion and paying for a retry. Keep the Auto preference for audit.
  if (compactedText &&
      (task == EffortTask::Quick || task == EffortTask::Conversation) &&
      useTightTextEffort())
    return preferred;

  // Prefer an advertised middle level over forcing an extreme. Native
  // DeepSeek maps medium and xhigh to high.
  if (levels.isEmpty()) {
    if (deepSeek || knownEffortLevels(*this))
      ReasoningEffort = preferred;
  } else if (levels.contains(preferred))
    ReasoningEffort = preferred;
  else if (deepSeek && preferred == "high" &&
           (levels.contains("medium") || levels.contains("xhigh")))
    ReasoningEffort = "high";
  else if (levels.contains("medium"))
    ReasoningEffort = deepSeek ? "high" : "medium";
  return preferred;
}

void ModelProfile::useShortReplyEffort(bool plainChat) {
  if (ReasoningEffort.isEmpty()) {
    useAutomaticEffort(EffortTask::Quick);
    return;
  }
  if (ReasoningEffort == "off")
    return;
  const auto levels =
      Capabilities["effort"].toObject()["supported_levels"].toArray();
  if (!plainChat || levels.isEmpty() || levels.contains("low"))
    ReasoningEffort = "low";
}

void ModelProfile::useReviewEffort() {
  // On this route implicit reasoning can exhaust the entire verdict window.
  // Use the existing short-reply policy for explicit settings and other routes.
  if (ReasoningEffort.isEmpty() && morphDeepSeekResponses(*this))
    ReasoningEffort = "none";
  else
    useShortReplyEffort(true);
}

void ModelProfile::useTextContinuationEffort() {
  if (!disableTextThinking(*this))
    useShortReplyEffort(true);
}

bool ModelProfile::tightChatCheckpoint() const {
  return deepSeekFamily() &&
         compactionOutputTokens() <= model_limits::kTightTextOutputTokens;
}

void ModelProfile::usePreflightEffort(bool afterTruncation) {
  if (afterTruncation || tightChatCheckpoint())
    useTextContinuationEffort();
  else
    useShortReplyEffort(true);
}

int ModelProfile::compactionOutputTokens(bool afterTruncation) const {
  // Preserve the profile's analysis allowance and leave room for the
  // retained exchanges. Only a truncated summary may use the extra space.
  const int available = std::min(
      OutputTokens, std::max(1, (ContextTokens - OutputTokens) /
                                    model_limits::kCompactOutputDivisor));
  if (afterTruncation)
    return available;
  const bool thinking = ReasoningEffort != "off" &&
                        (officialDeepSeek() || !ReasoningEffort.isEmpty());
  const int initial =
      thinking ? std::clamp(available / 2, model_limits::kCompactOutputTokens,
                            model_limits::kReasoningCompactOutputTokens)
               : model_limits::kCompactOutputTokens;
  return std::min(initial, available);
}
qint64 ModelProfile::compactionThreshold() const {
  const int percent = Trial == ChatTrial::Earlier
                          ? model_limits::kTrialAutoCompactPercent
                          : model_limits::kAutoCompactPercent;
  return qint64(ContextTokens - OutputTokens) * percent / 100;
}
QString ModelProfile::identity() const {
  const QByteArray bytes =
      QJsonDocument(
          QJsonObject{{"protocol", protocolName()},
                      {"endpoint", endpoint().toString()},
                      {"model", Model},
                      {"credential",
                       subscribed() ? subscriptionId(Plan) + ":" + CredentialId
                                    : CredentialId},
                      {"anthropicVersion", AnthropicVersion},
                      {"reasoningEffort", ReasoningEffort}})
          .toJson(QJsonDocument::Compact);
  return QString::fromLatin1(
      QCryptographicHash::hash(bytes, QCryptographicHash::Sha256).toHex());
}

bool ModelProfile::carriesKeysSafely() const {
  const QUrl url(BaseUrl, QUrl::StrictMode);
  if (url.scheme() == QLatin1String("https"))
    return true;
  const QHostAddress address(url.host());
  return url.scheme() == QLatin1String("http") &&
         (url.host().compare(QLatin1String("localhost"), Qt::CaseInsensitive) ==
              0 ||
          address.isLoopback());
}

bool ModelProfile::sameServer(const QString &first, const QString &second) {
  const QUrl a(first, QUrl::StrictMode), b(second, QUrl::StrictMode);
  const auto port = [](const QUrl &url) {
    return url.port(url.scheme() == QLatin1String("https") ? 443 : 80);
  };
  return a.isValid() && b.isValid() && a.scheme() == b.scheme() &&
         a.host().compare(b.host(), Qt::CaseInsensitive) == 0 &&
         port(a) == port(b);
}

bool ModelProfile::validate(QString &error, bool requireModel) const {
  if (subscribed() && !isSubscriptionEndpoint()) {
    error = Text::tr("Use the subscription provider’s API endpoint.");
    return false;
  }
  const QUrl url(BaseUrl, QUrl::StrictMode);
  if (!url.isValid() || (url.scheme() != "https" && url.scheme() != "http") ||
      url.host().isEmpty() || !url.userInfo().isEmpty() || url.hasFragment() ||
      url.hasQuery()) {
    error = Text::tr("The API URL must be a valid HTTP(S) address. Enter the "
                     "API key in its own field.");
    return false;
  }
  const QString path =
      url.path().endsWith('/') ? url.path().chopped(1) : url.path();
  const auto suffix = explicitEndpoint(path);
  if (!ProtocolDefault && !suffix.isEmpty() &&
      suffix != endpointSuffix(Protocol)) {
    error = Text::tr(
        "The API URL's endpoint path does not match the selected protocol.");
    return false;
  }
  if (requireModel && Model.trimmed().isEmpty()) {
    error = Text::tr("Enter a model name that the server supports.");
    return false;
  }
  if (Model.contains('\n') || Model.contains('\r') ||
      AdvisorModel.contains('\n') || AdvisorModel.contains('\r')) {
    error = Text::tr("The model name cannot contain line breaks.");
    return false;
  }
  if (requireModel && Plan == Subscription::OpenCodeGo &&
      goProtocol(Model, Capabilities) != Protocol) {
    error = Text::tr(
        "Choose a supported chat model from the OpenCode Go model list.");
    return false;
  }
  if (ContextTokens <= 0 || OutputTokens <= 0 ||
      OutputTokens >= ContextTokens) {
    error = Text::tr("The context window must be larger than the output limit, "
                     "and both must be positive integers.");
    return false;
  }
  if (TimeoutSeconds <= 0 ||
      TimeoutSeconds > std::numeric_limits<int>::max() / 1000 ||
      MaxAgents <= 0 || MaxDepth < 0) {
    error = Text::tr("The timeout and parallel task count must be positive "
                     "integers, and the subtask depth cannot be negative.");
    return false;
  }
  if (CompletionTokenField != "auto" && CompletionTokenField != "max_tokens" &&
      CompletionTokenField != "max_completion_tokens") {
    error = Text::tr("Invalid output field for Chat Completions.");
    return false;
  }
  if (!ReasoningEffort.isEmpty() && !knownEffort(ReasoningEffort) &&
      !(ReasoningEffort == "off" && officialDeepSeek())) {
    error = Text::tr("Unsupported reasoning effort. Leave it empty for Auto.");
    return false;
  }
  static const QRegularExpression version("^[0-9]{4}-[0-9]{2}-[0-9]{2}$");
  if (!version.match(AnthropicVersion).hasMatch()) {
    error = Text::tr("Enter the Claude API version as YYYY-MM-DD.");
    return false;
  }
  if (!CredentialId.isEmpty() &&
      (QUuid(CredentialId).isNull() ||
       QUuid(CredentialId).toString(QUuid::WithoutBraces) != CredentialId)) {
    error = Text::tr("Invalid model credential reference.");
    return false;
  }
  return true;
}

bool ModelProfile::allowsImages() const {
  if (ImageInput != "auto")
    return ImageInput == "enabled";
  // A private gateway can provide vision under an arbitrary model alias.
  return Capabilities["supports_images"].toBool(!officialDeepSeek());
}

QJsonObject ModelProfile::toJson() const {
  QJsonObject result{
      {"protocol", protocolId(ProtocolDefault.value_or(Protocol))},
      {"url", BaseUrl},
      {"model", Model},
      {"credentialId", CredentialId},
      {"contextTokens", ContextTokens},
      {"followModelContext", FollowModelContext},
      {"useModelDefaults", UseModelDefaults},
      {"outputTokens", OutputTokens},
      {"timeoutSeconds", TimeoutSeconds},
      {"maxAgents", MaxAgents},
      {"maxDepth", MaxDepth},
      {"anthropicVersion", AnthropicVersion},
      {"completionTokenField", CompletionTokenField},
      {"reasoningEffort", ReasoningEffort}};
  if (subscribed())
    result["subscription"] = subscriptionId(Plan);
  else if (ProtocolDefault)
    result["autoProtocol"] = true;
  if (!AdvisorModel.isEmpty()) {
    result["advisorModel"] = AdvisorModel;
    result["automaticAdvisor"] = AutomaticAdvisor;
    if (EffortAdvisor)
      result["effortAdvisor"] = true;
  }
  if (!Capabilities.isEmpty())
    result["capabilities"] = Capabilities;
  if (ImageInput != "auto")
    result["imageInput"] = ImageInput;
  return result;
}

std::optional<ModelProfile> ModelProfile::fromJson(const QJsonObject &value,
                                                   QString &error) {
  ModelProfile result;
  const auto protocol = value.value("protocol").toString();
  if (protocol == "responses")
    result.Protocol = ModelProtocol::Responses;
  else if (protocol == "messages")
    result.Protocol = ModelProtocol::Messages;
  else if (protocol == "chat-completions")
    result.Protocol = ModelProtocol::ChatCompletions;
  else {
    error = Text::tr("Unknown model protocol.");
    return std::nullopt;
  }
  for (const char *key :
       {"url", "model", "credentialId", "subscription", "anthropicVersion",
        "completionTokenField", "reasoningEffort"})
    if (value.contains(key) && !value.value(key).isString()) {
      error = Text::tr("Wrong type for model configuration field: %1")
                  .arg(QLatin1String(key));
      return std::nullopt;
    }
  // Older profiles may contain steerReplies. Validate but never enable it.
  for (const char *key : {"followModelContext", "useModelDefaults",
                          "autoProtocol", "effortAdvisor", "steerReplies"})
    if (value.contains(key) && !value[key].isBool()) {
      error = Text::tr("Wrong type for model configuration field: %1")
                  .arg(QLatin1String(key));
      return std::nullopt;
    }
  if (value.contains("imageInput")) {
    result.ImageInput = value["imageInput"].toString();
    if (result.ImageInput != "auto" && result.ImageInput != "enabled" &&
        result.ImageInput != "disabled") {
      error = Text::tr("Invalid image input setting.");
      return std::nullopt;
    }
  }
  const auto id = value["subscription"].toString();
  result.Plan = subscriptionFor(id);
  if (!result.subscribed() && value["autoProtocol"].toBool())
    result.ProtocolDefault = result.Protocol;
  if (!id.isEmpty() && !result.subscribed()) {
    error = Text::tr("Unknown subscription provider.");
    return std::nullopt;
  }
  result.FollowModelContext = value["followModelContext"].toBool();
  result.AdvisorModel = value.value("advisorModel").toString().trimmed();
  result.AutomaticAdvisor = !result.AdvisorModel.isEmpty() &&
                            value.value("automaticAdvisor").toBool();
  result.EffortAdvisor =
      !result.AdvisorModel.isEmpty() && value.value("effortAdvisor").toBool();
  result.BaseUrl = value.value("url").toString(result.BaseUrl).trimmed();
  result.Model = value.value("model").toString().trimmed();
  result.CredentialId = value.value("credentialId").toString();
  result.AnthropicVersion =
      value.value("anthropicVersion").toString(result.AnthropicVersion);
  result.CompletionTokenField =
      value.value("completionTokenField").toString(result.CompletionTokenField);
  // Older settings always serialized the OpenAI default. Migrate it only
  // on the official endpoint, not on gateways with an explicit override.
  if (result.Protocol == ModelProtocol::ChatCompletions &&
      result.CompletionTokenField == "max_completion_tokens" &&
      result.endpoint().host() == "api.deepseek.com")
    result.CompletionTokenField = "auto";
  result.ReasoningEffort = value.value("reasoningEffort").toString();
  if (result.ReasoningEffort == "auto")
    result.ReasoningEffort.clear();
  if (result.officialDeepSeek())
    result.ReasoningEffort = result.deepSeekEffort();
  result.Capabilities = capabilities(value["capabilities"].toObject());
  result.applyModelRoute();
  const auto integer = [&](const char *key, int &target) {
    if (!value.contains(key))
      return true;
    const auto raw = value.value(key);
    const double number = raw.toDouble(-1);
    if (!raw.isDouble() || !std::isfinite(number) ||
        std::floor(number) != number || number < 0 ||
        number > std::numeric_limits<int>::max())
      return false;
    target = static_cast<int>(number);
    return true;
  };
  if (!integer("contextTokens", result.ContextTokens) ||
      !integer("outputTokens", result.OutputTokens) ||
      !integer("timeoutSeconds", result.TimeoutSeconds) ||
      !integer("maxAgents", result.MaxAgents) ||
      !integer("maxDepth", result.MaxDepth)) {
    error = Text::tr(
        "Counts and limits in the model configuration must be valid integers.");
    return std::nullopt;
  }
  if (!result.validate(error, false))
    return std::nullopt;

  // Old clients wrote the generic pair even for an unconfigured model.
  // An explicit false now protects a manual choice of those very numbers.
  const bool legacy = !value.contains("useModelDefaults") &&
                      !result.FollowModelContext &&
                      result.ContextTokens == kDefaultContextTokens &&
                      result.OutputTokens == kDefaultOutputTokens;
  if (legacy || value["useModelDefaults"].toBool()) {
    const auto limits =
        modelDefaults(result.Model, QUrl(result.BaseUrl),
                      legacy ? 0 : value["contextTokens"].toInt(),
                      result.Capabilities.value("max_output_tokens").toInt());
    if (limits.Known) {
      result.UseModelDefaults = true;
      result.ContextTokens = limits.ContextTokens;
      result.OutputTokens = limits.OutputTokens;
    }
  }
  return result;
}
} // namespace neverd::harness
