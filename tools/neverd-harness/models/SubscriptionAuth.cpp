//===- SubscriptionAuth.cpp - Device authorization ------------------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// Device authorization for Grok and OpenCode Go. Never read another app's
/// session, forward a refresh token to a model, or replay an inference POST.
//===----------------------------------------------------------------------===//

#include "SubscriptionAuth.h"

#include "Credentials.h"
#include "ModelProfile.h"

#include <QDateTime>
#include <QDir>
#include <QEventLoop>
#include <QJsonDocument>
#include <QLockFile>
#include <QNetworkAccessManager>
#include <QNetworkReply>
#include <QNetworkRequest>
#include <QRegularExpression>
#include <QUrl>
#include <QtConcurrentRun>
#include <algorithm>
#include <initializer_list>
#include <limits>
#include <memory>
#include <utility>

namespace neverd::harness {
namespace {
// Public xAI coding client, with our own attribution. OpenCode Console
// accepts the harness's own client identifier and grants a scoped workspace.
constexpr auto kXaiClient = "b1a00492-073a-47ea-816f-4c329264a828";
constexpr auto kClient = "neverd-harness";
constexpr auto kScope =
    "openid profile email offline_access grok-cli:access api:access";
constexpr auto kDeviceGrant = "urn:ietf:params:oauth:grant-type:device_code";
enum class Operation { Code, Token, Revoke };
using Form = std::initializer_list<QPair<QByteArray, QString>>;

QUrl authEndpoint(Subscription provider, Operation operation) {
  const bool go = provider == Subscription::OpenCodeGo;
  switch (operation) {
  case Operation::Code:
    return QUrl(go ? "https://opencode.ai/console/auth/device/code"
                   : "https://auth.x.ai/oauth2/device/code");
  case Operation::Token:
    return QUrl(go ? "https://opencode.ai/console/auth/device/token"
                   : "https://auth.x.ai/oauth2/token");
  case Operation::Revoke:
    return QUrl(go ? "https://opencode.ai/console/auth/oauth/revoke"
                   : "https://auth.x.ai/oauth2/revoke");
  }
  Q_UNREACHABLE();
}

QNetworkReply *post(QNetworkAccessManager &network, Subscription provider,
                    Operation operation, Form fields) {
  Q_ASSERT(provider != Subscription::None);
  QNetworkRequest request(authEndpoint(provider, operation));
  request.setAttribute(QNetworkRequest::RedirectPolicyAttribute,
                       QNetworkRequest::ManualRedirectPolicy);
  request.setRawHeader("Accept", "application/json");
  request.setRawHeader("User-Agent", "NeverD-Harness/0.1.0");
  const bool go = provider == Subscription::OpenCodeGo;
  QByteArray body;
  if (go && operation != Operation::Revoke) {
    request.setHeader(QNetworkRequest::ContentTypeHeader, "application/json");
    QJsonObject payload{{"client_id", kClient}};
    if (operation == Operation::Code)
      payload["supports_org_scope"] = true;
    for (const auto &[name, value] : fields)
      payload[QString::fromLatin1(name)] = value;
    body = QJsonDocument(payload).toJson(QJsonDocument::Compact);
  } else {
    request.setHeader(QNetworkRequest::ContentTypeHeader,
                      "application/x-www-form-urlencoded");
    body = QByteArray("client_id=") + (go ? kClient : kXaiClient);
    if (operation == Operation::Code)
      body +=
          "&scope=" + QUrl::toPercentEncoding(kScope) + "&referrer=" + kClient;
    for (const auto &[name, value] : fields)
      body += '&' + name + '=' + QUrl::toPercentEncoding(value);
  }
  auto *reply = network.post(request, body);
  reply->setReadBufferSize(model_limits::kMaxCredentialBytes + 1);
  QObject::connect(reply, &QNetworkReply::readyRead, reply, [reply] {
    if (reply->bytesAvailable() > model_limits::kMaxCredentialBytes)
      reply->abort();
  });
  QTimer::singleShot(operation == Operation::Revoke
                         ? model_limits::kRevokeTimeoutMs
                         : model_limits::kSubscriptionAuthTimeoutMs,
                     reply, [reply] {
                       if (reply->isRunning())
                         reply->abort();
                     });
  return reply;
}

struct Response {
  int Status;
  QJsonObject Value;
  bool ok() const { return Status >= 200 && Status < 300; }
};

Response response(QNetworkReply &reply) {
  const int status =
      reply.attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
  if (!reply.isOpen() ||
      reply.bytesAvailable() > model_limits::kMaxCredentialBytes ||
      (status < 300 && reply.error() != QNetworkReply::NoError))
    return {};
  return {status, QJsonDocument::fromJson(reply.readAll()).object()};
}

// OpenCode returns relative URLs. Resolve them against its own origin, then
// enforce each issuer's allowlist even for the pre-filled browser link.
QString verificationUrl(Subscription provider, const QString &value) {
  if (value.isEmpty())
    return {};
  QUrl url(value, QUrl::StrictMode);
  if (provider == Subscription::OpenCodeGo)
    url = QUrl("https://opencode.ai/").resolved(url);
  if (!url.isValid() || url.scheme() != "https" || url.port(443) != 443 ||
      !url.userInfo().isEmpty())
    return {};
  const auto host = url.host();
  if (provider == Subscription::OpenCodeGo
          ? host == "opencode.ai"
          : (host == "x.ai" || host == "accounts.x.ai" || host == "auth.x.ai" ||
             host == "grok.com" || host == "accounts.grok.com" ||
             host == "auth.grok.com"))
    return url.toString(QUrl::FullyEncoded);
  return {};
}

bool usable(const QString &token) {
  return !token.isEmpty() && std::ranges::all_of(token, [](QChar c) {
    return c.unicode() > 0x20 && c.unicode() < 0x7f;
  });
}

QString encode(const QJsonObject &tokens) {
  return QString::fromUtf8(
      QJsonDocument(tokens).toJson(QJsonDocument::Compact));
}

// Retain only the two opaque tokens and an absolute renewal time. Never
// forward the optional ID token or use unverified claims for identity.
QJsonObject tokenRecord(const QJsonObject &reply,
                        const QString &previous = {}) {
  const auto access = reply["access_token"].toString();
  const auto refresh = reply.contains("refresh_token")
                           ? reply["refresh_token"].toString()
                           : previous;
  if (!usable(access) || !usable(refresh) ||
      (reply.contains("token_type") &&
       reply["token_type"].toString().compare("Bearer", Qt::CaseInsensitive)))
    return {};
  const auto now = QDateTime::currentSecsSinceEpoch();
  auto expires = now + model_limits::kAccessSeconds;
  if (reply.contains("expires_in")) {
    const int seconds = reply["expires_in"].toInt();
    if (seconds <= 0)
      return {};
    expires = now + seconds;
  } else {
    // An exp hint can shorten, never extend, the opaque-token default.
    const auto payload = access.section('.', 1, 1).toLatin1();
    const auto claims =
        QJsonDocument::fromJson(
            QByteArray::fromBase64(payload, QByteArray::Base64UrlEncoding))
            .object();
    if (const auto exp = claims["exp"].toInteger(); exp > 0)
      expires = std::min(expires, exp);
  }
  if (expires <= now)
    return {};
  return {{"access", access}, {"refresh", refresh}, {"expires", expires}};
}

QString expired() {
  return SubscriptionLogin::tr(
      "This code expired. Sign in again to get a new code.");
}

QString requestError(int status) {
  return status ? SubscriptionLogin::tr(
                      "Subscription authorization failed (HTTP %1).")
                      .arg(status)
                : SubscriptionLogin::tr(
                      "Could not reach the subscription provider. Check your "
                      "connection and try again.");
}
} // namespace

QString SubscriptionLogin::unavailable() {
  return tr("Subscription authorization is unavailable. Sign in again.");
}

SubscriptionLogin::SubscriptionLogin(QObject *parent,
                                     QNetworkAccessManager *network)
    : QObject(parent), Network(network) {
  Deadline.setSingleShot(true);
  Deadline.setTimerType(Qt::PreciseTimer);
  Poll.setSingleShot(true);
  Poll.setTimerType(Qt::PreciseTimer);
  connect(&Deadline, &QTimer::timeout, this, [this] { fail(expired()); });
  connect(&Poll, &QTimer::timeout, this, [this] {
    if (Deadline.remainingTime() <= 0)
      return fail(expired());
    Reply = post(*Network, Provider, Operation::Token,
                 {{"grant_type", kDeviceGrant}, {"device_code", Device}});
    connect(Reply, &QNetworkReply::finished, this, &SubscriptionLogin::receive);
  });
}

void SubscriptionLogin::start(Subscription provider) {
  stop();
  Provider = provider;
  if (provider == Subscription::None)
    return fail(unavailable());
  if (!Network)
    Network = new QNetworkAccessManager(this);
  State = {{"status", "requesting"}};
  Reply = post(*Network, Provider, Operation::Code, {});
  connect(Reply, &QNetworkReply::finished, this, &SubscriptionLogin::receive);
  emit changed();
}

void SubscriptionLogin::stop() {
  if (Reply) {
    Reply->disconnect(this);
    Reply->abort();
    Reply->deleteLater();
    Reply = nullptr;
  }
  Poll.stop();
  Deadline.stop();
  Device.clear();
  BrowserUrl.clear();
  Tokens = {};
}

void SubscriptionLogin::cancel() {
  if (State["status"] == "idle")
    return;
  stop();
  Provider = Subscription::None;
  State = {{"status", "idle"}};
  emit changed();
}

void SubscriptionLogin::fail(const QString &message) {
  stop();
  State = {{"status", "failed"}, {"message", message}};
  emit changed();
}

void SubscriptionLogin::receive() {
  const auto result = response(*Reply);
  Reply->deleteLater();
  Reply = nullptr;
  const auto &data = result.Value;
  if (Device.isEmpty()) {
    if (!result.ok())
      return fail(requestError(result.Status));
    const auto url =
        verificationUrl(Provider, data["verification_uri"].toString());
    const auto browser = data["verification_uri_complete"].toString();
    const auto complete = verificationUrl(Provider, browser);
    const auto code = data["user_code"].toString();
    const auto seconds = data.contains("expires_in")
                             ? data["expires_in"].toInt()
                             : model_limits::kDeviceSeconds;
    const auto interval = data.contains("interval")
                              ? data["interval"].toInt()
                              : model_limits::kDevicePollSeconds;
    static const QRegularExpression format(R"(\A[A-Za-z0-9-]+\z)");
    Device = data["device_code"].toString();
    if (!usable(Device) || !format.match(code).hasMatch() || url.isEmpty() ||
        (!browser.isEmpty() && complete.isEmpty()) || seconds <= 0 ||
        seconds > std::numeric_limits<int>::max() / 1000 || interval <= 0 ||
        interval > std::numeric_limits<int>::max() / 1000)
      return fail(tr(
          "The subscription provider returned an invalid sign-in response."));
    BrowserUrl = complete.isEmpty() ? url : complete;
    State = {{"status", "waiting"}, {"code", code}, {"url", url}};
    Deadline.start(seconds * 1000);
    Poll.start(interval * 1000);
    emit changed();
    return;
  }
  if (Deadline.remainingTime() <= 0)
    return fail(expired());
  if (result.ok() && !data.contains("error")) {
    auto tokens = tokenRecord(data);
    if (tokens.isEmpty())
      return fail(tr(
          "The subscription provider returned an invalid sign-in response."));
    stop();
    Tokens = std::move(tokens);
    State = {{"status", "approved"}};
    emit changed();
    return;
  }
  // OAuth error descriptions are not display strings: they can echo form data.
  const auto error = data["error"].toString();
  if (result.ok() || result.Status == 400 || result.Status == 403 ||
      result.Status == 429) {
    if (error == "authorization_pending" || error == "slow_down") {
      qint64 delay = Poll.interval();
      if (error == "slow_down")
        delay += model_limits::kDeviceSlowDownSeconds * 1000;
      if (delay < Deadline.remainingTime())
        Poll.start(int(delay));
      return;
    }
    if (error == "expired_token")
      return fail(expired());
    if (error == "access_denied" || error == "authorization_denied")
      return fail(tr("Subscription sign-in was denied."));
  }
  fail(requestError(result.Status));
}

QString SubscriptionLogin::bearer() const {
  return Tokens["expires"].toInteger() > QDateTime::currentSecsSinceEpoch()
             ? Tokens["access"].toString()
             : QString{};
}

QString SubscriptionLogin::credential() const {
  return Tokens.isEmpty() ? QString{} : encode(Tokens);
}

namespace {
// Keychain I/O and this bounded exchange run on a credential worker. Holding
// the same lock across read, rotation and write prevents standalone and
// workbench processes from both consuming the old refresh token.
Response exchange(QNetworkAccessManager *network, Subscription provider,
                  Operation operation, Form fields) {
  std::unique_ptr<QNetworkAccessManager> local;
  if (!network) {
    local = std::make_unique<QNetworkAccessManager>();
    network = local.get();
  }
  QEventLoop wait;
  std::unique_ptr<QNetworkReply> reply(
      post(*network, provider, operation, fields));
  QObject::connect(reply.get(), &QNetworkReply::finished, &wait,
                   &QEventLoop::quit);
  if (!reply->isFinished())
    wait.exec();
  return response(*reply);
}

QJsonObject readTokens(const Credentials &store, const QString &id) {
  QString saved, error;
  if (!store.read(id, saved, error))
    return {};
  const auto tokens = QJsonDocument::fromJson(saved.toUtf8()).object();
  if (!usable(tokens["access"].toString()) ||
      !usable(tokens["refresh"].toString()) ||
      tokens["expires"].toInteger() <= 0)
    return {};
  return tokens;
}
} // namespace

ModelAuthorization::Result subscriptionAccess(Subscription provider,
                                              const QString &directory,
                                              const QString &id,
                                              QNetworkAccessManager *network) {
  Q_ASSERT(provider != Subscription::None);
  QLockFile lock(QDir(directory).filePath(subscriptionId(provider) + ".lock"));
  lock.setStaleLockTime(0);
  if (!lock.tryLock(model_limits::kSubscriptionAuthTimeoutMs))
    return {{},
            SubscriptionLogin::tr(
                "Subscription authorization is busy. Try again.")};
  Credentials store(directory, provider);
  const auto saved = readTokens(store, id);
  if (saved.isEmpty())
    return {{},
            SubscriptionLogin::tr(
                "Could not read the subscription login. Unlock the system "
                "credential store or sign in again.")};
  if (saved["expires"].toInteger() >
      QDateTime::currentSecsSinceEpoch() + model_limits::kRefreshAheadSeconds)
    return {saved["access"].toString(), {}};

  const auto refresh = saved["refresh"].toString();
  const auto result =
      exchange(network, provider, Operation::Token,
               {{"grant_type", "refresh_token"}, {"refresh_token", refresh}});
  if (!result.ok())
    return {{},
            result.Value["error"] == "invalid_grant"
                ? SubscriptionLogin::unavailable()
                : requestError(result.Status)};
  const auto rotated = tokenRecord(result.Value, refresh);
  if (rotated.isEmpty())
    return {{}, SubscriptionLogin::unavailable()};
  QString error;
  if (!store.replaceSubscription(id, encode(rotated), error))
    return {{},
            SubscriptionLogin::tr(
                "Could not save the renewed subscription login. Unlock the "
                "system credential store and sign in again.")};
  return {rotated["access"].toString(), {}};
}

bool removeSubscriptionCredential(Subscription provider,
                                  const QString &directory, const QString &id,
                                  QNetworkAccessManager *network) {
  Q_ASSERT(provider != Subscription::None);
  QLockFile lock(QDir(directory).filePath(subscriptionId(provider) + ".lock"));
  lock.setStaleLockTime(0);
  if (!lock.tryLock(model_limits::kSubscriptionAuthTimeoutMs))
    return false;
  Credentials store(directory, provider);
  const auto saved = readTokens(store, id);
  if (!store.remove(id))
    return false;
  lock.unlock();
  // Local sign-out does not depend on connectivity.
  if (!saved.isEmpty())
    exchange(network, provider, Operation::Revoke,
             {{"token_type_hint", "refresh_token"},
              {"token", saved["refresh"].toString()}});
  return true;
}

void ModelAuthorization::resolve(const ModelProfile &profile,
                                 const QString &key, Callback done) {
  Q_ASSERT(!Pending);
  // Only an approved, unsaved login supplies a short-lived bearer directly.
  // Persisted profiles always resolve the typed record, even during a long run.
  if (profile.subscribed() && !profile.isSubscriptionEndpoint()) {
    done({}, SubscriptionLogin::unavailable());
    return;
  }
  if (profile.CredentialId.isEmpty() ||
      (!profile.subscribed() && profile.CredentialHome.isEmpty())) {
    done(key, {});
    return;
  }
  Pending = new QFutureWatcher<Result>(this);
  connect(Pending, &QFutureWatcher<Result>::finished, this,
          [this, done = std::move(done)] {
            const auto result = Pending->result();
            Pending->deleteLater();
            Pending = nullptr;
            done(result.first, result.second);
          });
  Pending->setFuture(QtConcurrent::run([provider = profile.Plan,
                                        directory = profile.CredentialHome,
                                        id = profile.CredentialId] {
    if (directory.isEmpty())
      return Result{{}, SubscriptionLogin::unavailable()};
    if (provider == Subscription::None) {
      Result result;
      Credentials(directory).read(id, result.first, result.second);
      return result;
    }
    return subscriptionAccess(provider, directory, id);
  }));
}

bool ModelAuthorization::cancel() {
  if (!Pending)
    return false;
  Pending->disconnect(this);
  Pending->deleteLater();
  Pending = nullptr;
  return true;
}
} // namespace neverd::harness
