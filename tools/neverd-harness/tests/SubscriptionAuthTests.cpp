//===- SubscriptionAuthTests.cpp - Subscription sign-in tests -------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// Script the transport, not the authorization state machine. These tests never
/// open a browser or make network requests.
//===----------------------------------------------------------------------===//

#include "app/HarnessController.h"
#include "models/Credentials.h"
#include "models/ModelClient.h"
#include "models/ModelMetadataLookup.h"
#include "models/SubscriptionAuth.h"
#include "platform/Keyring.h"

#include <QJsonDocument>
#include <QTcpServer>
#include <QTcpSocket>
#include <QTemporaryDir>
#include <QUrlQuery>
#include <QtConcurrentRun>
#include <QtTest>
#include <algorithm>
#include <cstring>

using namespace neverd::harness;

// Windows DPAPI records already live under each test's temporary directory.
#ifndef Q_OS_WIN
namespace neverd::harness::keyring {
static QMutex Mutex;
static QMap<QString, QByteArray> Keys;
static bool Locked = false;
bool store(const QString &id, const QByteArray &secret, QString &) {
  QMutexLocker lock(&Mutex);
  if (Locked)
    return false;
  Keys[id] = secret;
  return true;
}
bool read(const QString &id, QByteArray &secret, QString &) {
  QMutexLocker lock(&Mutex);
  secret = Keys.value(id);
  return !secret.isEmpty();
}
bool remove(const QString &id) {
  QMutexLocker lock(&Mutex);
  Keys.remove(id);
  return true;
}
} // namespace neverd::harness::keyring
#endif

namespace {
struct Reply final : QNetworkReply {
  QByteArray Body;
  Reply(QObject *owner, const QNetworkRequest &request, int status,
        QJsonObject data)
      : QNetworkReply(owner),
        Body(QJsonDocument(data).toJson(QJsonDocument::Compact)) {
    setRequest(request);
    setUrl(request.url());
    setAttribute(QNetworkRequest::HttpStatusCodeAttribute, status);
    setHeader(QNetworkRequest::ContentTypeHeader, "application/json");
    open(QIODevice::ReadOnly | QIODevice::Unbuffered);
    QTimer::singleShot(0, this, [this] {
      if (!isFinished()) {
        emit readyRead();
        if (!isFinished()) {
          setFinished(true);
          emit finished();
        }
      }
    });
  }
  void abort() override {
    if (isFinished())
      return;
    setError(OperationCanceledError, "cancelled");
    setFinished(true);
    emit finished();
  }
  qint64 bytesAvailable() const override { return Body.size(); }
  qint64 readData(char *data, qint64 count) override {
    if (Body.isEmpty())
      return -1;
    const auto size = std::min<qint64>(count, Body.size());
    std::memcpy(data, Body.data(), size);
    Body.remove(0, size);
    return size;
  }
};

struct Network final : QNetworkAccessManager {
  struct Call {
    Operation Method;
    QNetworkRequest Request;
    QByteArray Body;
    qint64 Time;
    QString field(const QString &name) const {
      return QUrlQuery(QString::fromUtf8(Body))
          .queryItemValue(name, QUrl::FullyDecoded);
    }
  };
  QElapsedTimer Clock;
  QList<Call> Calls;
  QList<QPair<int, QJsonObject>> Replies;
  Network() { Clock.start(); }
  QNetworkReply *createRequest(Operation op, const QNetworkRequest &request,
                               QIODevice *body) override {
    Calls.append(
        {op, request, body ? body->readAll() : QByteArray{}, Clock.elapsed()});
    if (Replies.isEmpty())
      return new Reply(this, request, 500, {});
    const auto [status, data] = Replies.takeFirst();
    return new Reply(this, request, status, data);
  }
};

QJsonObject device() {
  return {{"device_code", "device+secret/=&"},
          {"user_code", "ABCD-EFGH"},
          {"verification_uri", "https://x.ai/activate"},
          {"verification_uri_complete", "https://x.ai/activate?code=ABCD-EFGH"},
          {"expires_in", 30},
          {"interval", 1}};
}

QJsonObject tokens() {
  return {{"access_token", "access-secret"},
          {"refresh_token", "refresh+secret/=&"},
          {"id_token", "unused-id"},
          {"token_type", "bearer"},
          {"expires_in", 3600}};
}

QJsonObject openCodeDevice() {
  auto result = device();
  result["verification_uri"] = "/console/device";
  result["verification_uri_complete"] =
      "/console/device?user_code=ABCD-EFGH&client_id=neverd-harness";
  return result;
}

QString record(qint64 expires) {
  return QString::fromUtf8(
      QJsonDocument(QJsonObject{{"access", "old-access"},
                                {"refresh", "old+refresh/=&"},
                                {"expires", expires}})
          .toJson(QJsonDocument::Compact));
}

class SubscriptionAuthTests final : public QObject {
  Q_OBJECT
private slots:
  void cleanup() {
#ifndef Q_OS_WIN
    QMutexLocker lock(&keyring::Mutex);
    keyring::Locked = false;
    keyring::Keys.clear();
#endif
  }

  void deviceApprovalStaysPrivate() {
    Network net;
    net.Replies = {{200, device()},
                   {400, {{"error", "authorization_pending"}}},
                   {400, {{"error", "slow_down"}}},
                   {200, tokens()}};
    SubscriptionLogin login(nullptr, &net);
    QSignalSpy changes(&login, &SubscriptionLogin::changed);
    login.start(Subscription::Grok);
    QCOMPARE(login.state()["status"], "requesting");
    QTRY_COMPARE(login.state()["status"], "waiting");
    const auto state = login.state();
    QCOMPARE(state.size(), 3);
    QCOMPARE(state["code"], "ABCD-EFGH");
    QCOMPARE(state["url"], "https://x.ai/activate");
    QCOMPARE(login.browserUrl(),
             device()["verification_uri_complete"].toString());
    QVERIFY(login.credential().isEmpty() && login.bearer().isEmpty());
    QTRY_COMPARE_WITH_TIMEOUT(login.state()["status"], "approved", 20000);
    QCOMPARE(changes.size(), 3);
    QCOMPARE(net.Calls.size(), 4);
    const auto &first = net.Calls.first();
    QCOMPARE(first.Request.url(), QUrl("https://auth.x.ai/oauth2/device/code"));
    QCOMPARE(first.field("scope"),
             "openid profile email offline_access grok-cli:access api:access");
    QCOMPARE(first.field("referrer"), "neverd-harness");
    QVERIFY(!first.field("client_id").isEmpty());
    for (auto &call : net.Calls) {
      QCOMPARE(call.Method, Network::PostOperation);
      QCOMPARE(
          call.Request.header(QNetworkRequest::ContentTypeHeader).toString(),
          "application/x-www-form-urlencoded");
      QCOMPARE(call.Request.attribute(QNetworkRequest::RedirectPolicyAttribute)
                   .toInt(),
               int(QNetworkRequest::ManualRedirectPolicy));
      QCOMPARE(call.field("client_id"), first.field("client_id"));
      QVERIFY(!call.Request.hasRawHeader("Authorization"));
      QVERIFY(!call.Body.contains("ABCD") &&
              !call.Body.contains("client_secret"));
    }
    const auto &last = net.Calls.last();
    QCOMPARE(last.Request.url(), QUrl("https://auth.x.ai/oauth2/token"));
    QCOMPARE(last.field("grant_type"),
             "urn:ietf:params:oauth:grant-type:device_code");
    QCOMPARE(last.field("device_code"), "device+secret/=&");
    QVERIFY(last.Body.contains("%2B"));
    QVERIFY(last.Time - net.Calls[2].Time >= 5999);
    QCOMPARE(login.state().size(), 1);
    QVERIFY(login.browserUrl().isEmpty());
    QCOMPARE(login.bearer(), "access-secret");
    QVERIFY(!login.credential().contains("unused-id"));
    QVERIFY(!login.credential().contains("device"));
    login.cancel();
    QVERIFY(login.bearer().isEmpty() && login.credential().isEmpty());
    QCOMPARE(login.state()["status"], "idle");
  }

  void openCodeUsesGoOnlyAndSeparatesConversations() {
    constexpr auto go = Subscription::OpenCodeGo;
    Network net;
    auto challenge = openCodeDevice();
    challenge["verification_uri_complete"] = "//accounts.x.ai/activate";
    net.Replies = {{200, challenge},
                   {200, openCodeDevice()},
                   {400, {{"error", "authorization_pending"}}},
                   {200, tokens()}};
    SubscriptionLogin login(nullptr, &net);
    login.start(go);
    QTRY_COMPARE(login.state()["status"], "failed");
    QVERIFY(login.browserUrl().isEmpty());
    login.start(go);
    QTRY_COMPARE(login.state()["status"], "waiting");
    QCOMPARE(login.state()["url"], "https://opencode.ai/console/device");
    QCOMPARE(login.browserUrl(),
             "https://opencode.ai/console/"
             "device?user_code=ABCD-EFGH&client_id=neverd-harness");
    QTRY_COMPARE(login.state()["status"], "approved");
    QCOMPARE(net.Calls.size(), 4);
    const auto &code = net.Calls[1];
    QCOMPARE(code.Request.url(),
             QUrl("https://opencode.ai/console/auth/device/code"));
    const auto payload = QJsonDocument::fromJson(code.Body).object();
    QCOMPARE(payload["client_id"], "neverd-harness");
    QCOMPARE(payload["supports_org_scope"], true);
    QVERIFY(!payload.contains("scope"));
    const auto &token = net.Calls.last();
    QCOMPARE(token.Request.url(),
             QUrl("https://opencode.ai/console/auth/device/token"));
    const auto fields = QJsonDocument::fromJson(token.Body).object();
    QCOMPARE(fields["device_code"], "device+secret/=&");
    QCOMPARE(fields["client_id"], "neverd-harness");
    for (const auto &call : net.Calls) {
      QCOMPARE(
          call.Request.header(QNetworkRequest::ContentTypeHeader).toString(),
          "application/json");
      QVERIFY(!call.Request.hasRawHeader("Authorization"));
    }

    auto profile = ModelProfile::subscriptionDefaults(go);
    QString error;
    QVERIFY(profile.validate(error));
    QCOMPARE(profile.Model, "kimi-k3");
    QCOMPARE(profile.modelsEndpoint(),
             QUrl("https://opencode.ai/inference/go/v1/models"));
    profile.bindConversation("project-one", "private-chat");
    auto request = modelRequest(profile, login.bearer());
    QVERIFY(request);
    QCOMPARE(
        request->url(),
        QUrl("https://opencode.ai/inference/go/openai/v1/chat/completions"));
    QCOMPARE(request->rawHeader("Authorization"), "Bearer access-secret");
    QVERIFY(request->rawHeader("User-Agent").startsWith("NeverD-Harness/"));
    const auto session = request->rawHeader("x-opencode-session");
    QVERIFY(session.startsWith("ses_") && !session.contains("private"));
    QVERIFY(!QJsonDocument(profile.toJson()).toJson().contains(session));
    profile.bindConversation("project-one", "private-chat");
    QCOMPARE(
        modelRequest(profile, login.bearer())->rawHeader("x-opencode-session"),
        session);
    profile.bindConversation("project-one", "side-chat");
    QVERIFY(modelRequest(profile, login.bearer())
                ->rawHeader("x-opencode-session") != session);
    for (const auto *url :
         {"https://opencode.ai/inference/openai/v1",
          "https://opencode.ai/zen/v1", "https://api.x.ai/v1"}) {
      profile.BaseUrl = url;
      QVERIFY(!modelRequest(profile, login.bearer()));
      QVERIFY(!ModelProfile::fromJson(profile.toJson(), error));
    }
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const Credentials store(dir.path(), go);
    QString id, saved;
    QVERIFY(store.store(record(1), id, error));
    QVERIFY(
        !Credentials(dir.path(), Subscription::Grok).read(id, saved, error));
    net.Replies = {{200, tokens()}, {200, {}}};
    QCOMPARE(subscriptionAccess(go, dir.path(), id, &net).first,
             "access-secret");
    const auto refresh =
        QJsonDocument::fromJson(net.Calls.last().Body).object();
    QCOMPARE(refresh["grant_type"], "refresh_token");
    QCOMPARE(refresh["refresh_token"], "old+refresh/=&");
    QCOMPARE(refresh["client_id"], "neverd-harness");
    QVERIFY(removeSubscriptionCredential(go, dir.path(), id, &net));
    QCOMPARE(net.Calls.last().Request.url(),
             QUrl("https://opencode.ai/console/auth/oauth/revoke"));
    QCOMPARE(net.Calls.last().field("token"), "refresh+secret/=&");
  }

  void openCodeRoutesOnlyCompatibleChatModels() {
    auto base = ModelProfile::subscriptionDefaults(Subscription::OpenCodeGo);
    QCOMPARE(base.Protocol, ModelProtocol::ChatCompletions);
    const auto catalog = QJsonDocument::fromJson(R"({"data":[
      {"id":"kimi-k3","type":"chat","recommended_api":"chat-completions",
       "modalities":{"input":["text","image/png"]},
       "api":{"chat-completions":{}},"limit":{"context":1048576,"output":65536}},
      {"id":"grok-4.7","type":"chat","recommended_api":"responses","api":{"responses":{}}},
      {"id":"claude-haiku-5-5","type":"chat","recommended_api":"messages","api":{"messages":{}}},
      {"id":"new-model","type":"chat","recommended_api":"messages",
       "modalities":{"input":["text"]},
       "api":{"messages":{"base_url":"https:\/\/other.example/"}},
       "limit":{"context":64000,"output":16000}},
      {"id":"decision","type":"decision","recommended_api":"responses","api":{"responses":{}}},
      {"id":"embedding","type":"embedding","recommended_api":"embeddings"},
      {"id":"other-api","type":"chat","recommended_api":"generate-content"},
      {"id":"missing-api","type":"chat","recommended_api":"responses"}
    ]})")
                             .object();
    Network net;
    net.Replies = {{200, catalog}};
    const QString bearer = "go-bearer";
    ModelMetadataLookup lookup(nullptr, &net);
    QSignalSpy listed(&lookup, &ModelMetadataLookup::listed);
    lookup.start(base, bearer, ModelMetadataLookup::Query::List);
    QTRY_COMPARE(listed.size(), 1);
    const auto models = listed.front()[0].toJsonArray();
    QCOMPARE(models.size(), 4);
    QCOMPARE(models.first().toObject()["contextTokens"].toInt(), 1048576);
    QCOMPARE(net.Calls.first().Request.url(), base.modelsEndpoint());
    QVERIFY(!QJsonDocument(models).toJson().contains("other.example"));
    const auto chat =
        QJsonDocument::fromJson(
            R"({"choices":[{"message":{"role":"assistant","content":"Ready"},"finish_reason":"stop"}]})")
            .object();
    const auto response =
        QJsonDocument::fromJson(
            R"({"status":"completed","output":[{"type":"message","role":"assistant","content":[{"type":"output_text","text":"Ready"}]}]})")
            .object();
    const auto message =
        QJsonDocument::fromJson(
            R"({"type":"message","role":"assistant","stop_reason":"end_turn","content":[{"type":"text","text":"Ready"}]})")
            .object();
    net.Replies = {{200, chat},
                   {200, response},
                   {200, message},
                   {200, message},
                   {200, catalog}};
    const QStringList routes{"openai/v1/chat/completions",
                             "openai/v1/responses", "anthropic/v1/messages",
                             "anthropic/v1/messages"};
    QString error;
    for (int i = 0; i < models.size(); ++i) {
      const auto item = models[i].toObject();
      auto form = base.toJson();
      form["model"] = item["id"];
      form["capabilities"] = item["capabilities"];
      auto profile = ModelProfile::fromJson(form, error);
      QVERIFY2(profile && profile->validate(error), qPrintable(error));
      if (i == 0 || i == 3) {
        QCOMPARE(profile->Capabilities.value("supports_images"),
                 QJsonValue(i == 0));
        QCOMPARE(profile->allowsImages(), i == 0);
      } else {
        QVERIFY(!profile->Capabilities.contains("supports_images"));
      }
      if (i < 3) {
        // Typed IDs use the same routes without a fetch at dispatch.
        base.useAdvisorModel(profile->Model);
        QCOMPARE(base.endpoint(), profile->endpoint());
      }
      ModelClient model(nullptr, &net);
      int turns = 0;
      QString text;
      connect(&model, &ModelClient::finished, this, [&](const ModelTurn &turn) {
        ++turns;
        text = turn.Text;
      });
      model.start(*profile, bearer, "Hello", {}, {});
      QTRY_COMPARE(turns, 1);
      QCOMPARE(text, "Ready");
      const auto &call = net.Calls.last();
      QCOMPARE(call.Request.url(),
               QUrl("https://opencode.ai/inference/go/" + routes[i]));
      const auto body = QJsonDocument::fromJson(call.Body).object();
      QCOMPARE(body["model"], item["id"]);
      QCOMPARE(body.contains("input"), i == 1);
      QCOMPARE(body.contains("messages"), i != 1);
      QCOMPARE(body.contains("max_tokens"), i != 1);
      QCOMPARE(call.Request.hasRawHeader("anthropic-version"), i >= 2);
      if (i == 3) {
        ModelMetadataLookup context(nullptr, &net);
        QSignalSpy resolved(&context, &ModelMetadataLookup::resolved);
        context.start(*profile, bearer, ModelMetadataLookup::Query::Context);
        QTRY_COMPARE(resolved.size(), 1);
        QCOMPARE(resolved.first()[0].toInt(), 64000);
        QCOMPARE(
            resolved.first()[1].toJsonObject()["max_output_tokens"].toInt(),
            16000);
        QCOMPARE(net.Calls.last().Request.url(), base.modelsEndpoint());
      }
    }
    QCOMPARE(net.Calls.size(), 6);
    for (const auto &call : net.Calls) {
      QCOMPARE(call.Request.rawHeader("Authorization"), "Bearer go-bearer");
      QVERIFY(!call.Request.hasRawHeader("x-api-key"));
      QVERIFY(!call.Request.rawHeader("x-opencode-session").isEmpty());
    }
    base.useAdvisorModel("unlisted-unknown");
    QVERIFY(!base.validate(error));
  }

  void savedSubscriptionsSwitchWithoutRelogin() {
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    Network net;
    auto otherTokens = tokens();
    otherTokens["access_token"] = "go-secret";
    otherTokens["refresh_token"] = "go-refresh";
    net.Replies = {{200, device()},
                   {200, tokens()},
                   {200, openCodeDevice()},
                   {200, otherTokens}};
    HarnessController controller(dir.path(), nullptr, &net);
    QString error;
    QVERIFY(controller.initializeModelOnly(error));
    QSignalSpy saved(&controller, &HarnessController::modelSettingsSaved);
    controller.beginSubscriptionLogin("grok");
    QTRY_COMPARE(controller.subscriptionLogin()["status"].toString(),
                 "approved");
    const auto first = controller.subscriptionLogin()["settings"].toMap();
    auto wrong = ModelProfile::subscriptionDefaults(Subscription::OpenCodeGo)
                     .toJson()
                     .toVariantMap();
    wrong["subscriptionDraft"] = true;
    QVERIFY(!controller.updateModelSettings(wrong, {}, false, {}));
    QVERIFY(controller.updateModelSettings(first, {}, false, {}));
    QTRY_COMPARE(saved.size(), 1);
    // Exercise the desktop handoff without opening a real browser. The
    // pre-filled URL is issued only while this challenge is pending.
    QSignalSpy browser(&controller, &HarnessController::desktopUrlRequested);
    connect(&controller, &HarnessController::subscriptionLoginChanged,
            &controller, [&] {
              if (controller.subscriptionLogin()["status"] == "waiting")
                controller.openSubscriptionLogin();
            });
    controller.beginSubscriptionLogin("opencode-go");
    QTRY_COMPARE(controller.subscriptionLogin()["status"].toString(),
                 "approved");
    controller.openSubscriptionLogin();
    QCOMPARE(browser.size(), 1);
    QCOMPARE(browser.first()[0].toString(),
             "https://opencode.ai/console/"
             "device?user_code=ABCD-EFGH&client_id=neverd-harness");
    auto second = controller.subscriptionLogin()["settings"].toMap();
    QCOMPARE(second["subscription"].toString(), "opencode-go");
    QVERIFY(!controller.updateModelSettings(first, {}, false, {}));
    QVERIFY(controller.updateModelSettings(second, {}, false, {}));
    QTRY_COMPARE(saved.size(), 2);
    QCOMPARE(controller.savedSubscriptions().keys(), QStringList{"grok"});
    QVERIFY(!controller.savedSubscriptions()["grok"].toMap().contains(
        "credentialId"));
    HarnessController reopened(dir.path());
    QVERIFY(reopened.initializeModelOnly(error));
    QCOMPARE(reopened.modelSettings()["model"].toString(), "kimi-k3");
    QVERIFY(reopened.updateModelSettings(
        reopened.savedSubscriptions()["grok"].toMap(), {}, false, {}));
    QCOMPARE(reopened.modelSettings()["model"].toString(), "grok-4.7");
    QCOMPARE(reopened.savedSubscriptions().keys(), QStringList{"opencode-go"});
    QCOMPARE(net.Calls.size(), 4);

    QFile file(dir.filePath("config.json"));
    QVERIFY(file.open(QIODevice::ReadOnly));
    const auto bytes = file.readAll();
    file.close();
    QVERIFY(!bytes.contains("secret") && !bytes.contains("refresh"));
    const auto config = QJsonDocument::fromJson(bytes).object();
    const auto active = config["model"].toObject()["credentialId"].toString();
    const auto inactive = config["savedSubscriptions"]
                              .toObject()["opencode-go"]
                              .toObject()["credentialId"]
                              .toString();
    QCOMPARE(
        subscriptionAccess(Subscription::Grok, dir.path(), active, &net).first,
        "access-secret");
    QCOMPARE(
        subscriptionAccess(Subscription::OpenCodeGo, dir.path(), inactive, &net)
            .first,
        "go-secret");
    // Revoke through the test transport first. No live traffic on sign-out.
    net.Replies = {{200, {}}, {200, {}}};
    QVERIFY(removeSubscriptionCredential(Subscription::OpenCodeGo, dir.path(),
                                         inactive, &net));
    QVERIFY(reopened.signOutSubscription("opencode-go"));
    QTRY_VERIFY(!reopened.credentialBusy());
    QVERIFY(reopened.savedSubscriptions().isEmpty());
    QCOMPARE(reopened.modelSettings()["subscription"].toString(), "grok");
    QVERIFY(removeSubscriptionCredential(Subscription::Grok, dir.path(), active,
                                         &net));
  }

  void saveRetryRestartAndRestoreApiProfile() {
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    Network net;
    net.Replies = {{200, device()}, {200, tokens()}};
    const auto file = dir.filePath("config.json");
    const auto bytes = [&] {
      QFile f(file);
      return f.open(QIODevice::ReadOnly) ? f.readAll() : QByteArray{};
    };
    const auto config = [&] {
      return QJsonDocument::fromJson(bytes()).object();
    };
    const Credentials api(dir.path()), grok(dir.path(), Subscription::Grok);
    QTcpServer local;
    QVERIFY(local.listen(QHostAddress::LocalHost));
    QString error, record;
    HarnessController controller(dir.path(), nullptr, &net);
    QVERIFY(controller.initializeModelOnly(error));
    auto initial = controller.modelSettings();
    initial["url"] = QString("http://127.0.0.1:%1/v1").arg(local.serverPort());
    initial["model"] = "previous";
    initial["maxAgents"] = 2;
    initial["imageInput"] = "disabled";
    QSignalSpy saved(&controller, &HarnessController::modelSettingsSaved);
    QVERIFY(controller.updateModelSettings(initial, "previous-key", false, {}));
    QTRY_COMPARE(saved.size(), 1);
    QVERIFY(
        controller.configureAdvisor(initial["url"].toString(), "helper", true));
    const auto original = config()["model"].toObject();
    const auto apiId = original["credentialId"].toString();
    QVERIFY(!apiId.isEmpty());

    controller.beginSubscriptionLogin("grok");
    QTRY_COMPARE(controller.subscriptionLogin()["status"].toString(),
                 "approved");
    const auto state =
        QJsonDocument::fromVariant(controller.subscriptionLogin()).toJson();
    QVERIFY(!state.contains("secret") && !state.contains("credentialId"));
    const auto draft = controller.subscriptionLogin()["settings"].toMap();
    QVERIFY(draft["subscription"].toString() == "grok" &&
            draft["subscriptionDraft"].toBool());
    QCOMPARE(draft["maxAgents"].toInt(), 2);
    QCOMPARE(config()["model"].toObject(), original);
    QVERIFY(!controller.updateModelSettings(draft, "unrelated", false, {}));
    auto edited = draft;
    edited["url"] = initial["url"];
    QVERIFY(!controller.updateModelSettings(edited, {}, false, {}));

    // Force the config commit to fail after the credential write. The old
    // connection must survive, and the approved draft must still be usable.
    const auto backup = dir.filePath("original");
    QVERIFY(QFile::rename(file, backup));
    QVERIFY(QDir().mkdir(file));
    QSignalSpy errors(&controller, &HarnessController::operationError);
    QVERIFY(controller.updateModelSettings(draft, {}, false, {}));
    QTRY_VERIFY(!controller.credentialBusy());
    QCOMPARE(errors.size(), 1);
    QCOMPARE(saved.size(), 1);
    QCOMPARE(controller.modelSettings()["model"], "previous");
    QCOMPARE(controller.subscriptionLogin()["status"], "approved");
    QVERIFY(QDir().rmdir(file));
    QVERIFY(QFile::rename(backup, file));
    QVERIFY(controller.updateModelSettings(draft, {}, false, {}));
    QTRY_COMPARE(saved.size(), 2);
    QCOMPARE(controller.subscriptionLogin()["status"], "idle");
    QCOMPARE(config()["beforeSubscription"].toObject(), original);
    const auto model = config()["model"].toObject();
    const auto grokId = model["credentialId"].toString();
    QVERIFY(!grokId.isEmpty() && grokId != apiId);
    QVERIFY(!model.contains("advisorModel"));
    QVERIFY(!bytes().contains("secret") && !bytes().contains("previous-key"));
    QVERIFY(grok.read(grokId, record, error) &&
            record.contains("refresh+secret"));
    QVERIFY(api.read(apiId, record, error));
    QCOMPARE(record, "previous-key");

    // The inactive API connection can be previewed before switching. Its
    // original key stays scoped to its server, never the subscription.
    const auto custom = controller.savedApiSettings();
    QCOMPARE(custom["url"], initial["url"]);
    QCOMPARE(custom["imageInput"], "disabled");
    QVERIFY(custom["hasKey"].toBool() && !custom.contains("credentialId"));
    auto moved = custom;
    moved["url"] = "https://example.invalid/v1";
    QVERIFY(!controller.updateModelSettings(moved, {}, false, {}));
    controller.testConnection(moved, {}, false);
    QVERIFY(!controller.testingConnection());
    for (const QString protocol :
         {"responses", "chat-completions", "messages"}) {
      auto form = custom;
      form["protocol"] = protocol;
      controller.testConnection(form, {}, false);
      QTRY_VERIFY(local.hasPendingConnections());
      auto *peer = local.nextPendingConnection();
      QTRY_VERIFY(peer->peek(8192).contains("\r\n\r\n"));
      const auto request = peer->readAll().toLower();
      const bool messages = protocol == "messages";
      const auto route = protocol == "chat-completions" ? "chat/completions"
                         : messages                     ? "messages"
                                                        : "responses";
      QVERIFY(request.startsWith(QByteArray("post /v1/") + route + " "));
      QVERIFY(request.contains(messages
                                   ? "x-api-key: previous-key\r\n"
                                   : "authorization: bearer previous-key\r\n"));
      QVERIFY(!request.contains("secret") && !request.contains("x-opencode-"));
      peer->write("HTTP/1.1 403 Forbidden\r\nContent-Length: 0\r\n"
                  "Connection: close\r\n\r\n");
      peer->disconnectFromHost();
      QTRY_VERIFY(!controller.testingConnection());
      QCOMPARE(config()["model"].toObject(), model);
    }
    QVERIFY(controller.updateModelSettings(custom, {}, false, {}));
    QCOMPARE(config()["model"].toObject(), original);
    QVERIFY(controller.savedApiSettings().isEmpty());
    QVERIFY(controller.updateModelSettings(
        controller.savedSubscriptions()["grok"].toMap(), {}, false, {}));
    QCOMPARE(config()["model"].toObject(), model);
    QCOMPARE(config()["beforeSubscription"].toObject(), original);
    QVERIFY(grok.read(grokId, record, error));

    // The workbench reads the same profile but does not load a subscription
    // record as an API key, or need to open the user's standalone workspace.
    HarnessController workbench(dir.path());
    QVERIFY(workbench.reloadWorkbenchModel(error));
    QVERIFY(!workbench.credentialBusy());
    QCOMPARE(workbench.modelSettings(), controller.modelSettings());

    // Reopen without touching any project, just like the CLI. Revoke through
    // the mock first: local sign-out must work even if access was already lost.
    HarnessController reopened(dir.path());
    QVERIFY(reopened.initializeModelOnly(error));
    QVERIFY(reopened.modelSettings()["subscription"].toString() == "grok");
    QVERIFY(!reopened.modelSettings()["hasKey"].toBool());
    net.Replies.append({200, QJsonObject{}});
    QVERIFY(removeSubscriptionCredential(Subscription::Grok, dir.path(), grokId,
                                         &net));
    QVERIFY(reopened.signOutSubscription("grok"));
    QTRY_VERIFY(!reopened.credentialBusy());
    QCOMPARE(config()["model"].toObject(), original);
    QVERIFY(!config().contains("beforeSubscription"));
    QVERIFY(workbench.reloadWorkbenchModel(error));
    QTRY_VERIFY(!workbench.credentialBusy());
    QCOMPARE(workbench.modelSettings(), reopened.modelSettings());
    QVERIFY(api.read(apiId, record, error));
    QCOMPARE(record, "previous-key");
    QVERIFY(api.remove(apiId));
  }

  void cancellationExpiryAndDenial() {
    Network net;
    auto shortLived = device();
    shortLived["expires_in"] = 1;
    shortLived["interval"] = 3;
    net.Replies = {
        {200, device()},
        {200, shortLived},
        {200, device()},
        {400, {{"error", "access_denied"}, {"error_description", "private"}}}};
    SubscriptionLogin login(nullptr, &net);
    login.start(Subscription::Grok);
    login.cancel();
    QCoreApplication::processEvents();
    QCOMPARE(login.state()["status"], "idle");
    login.start(Subscription::Grok);
    QTRY_COMPARE(login.state()["status"], "failed");
    QVERIFY(login.state()["message"].toString().contains("expired"));
    QCOMPARE(net.Calls.size(), 2);
    login.start(Subscription::Grok);
    QTRY_COMPARE(login.state()["status"], "failed");
    QVERIFY(login.state()["message"].toString().contains("denied"));
    QVERIFY(!login.state()["message"].toString().contains("private"));
    QVERIFY(!login.state().contains("code"));
    QVERIFY(login.bearer().isEmpty());
  }

  void rejectsUntrustedLinksAndBadGrants() {
    Network net;
    SubscriptionLogin login(nullptr, &net);
    for (const auto *url :
         {"http://x.ai/auth", "https://x.ai.example.org/activate",
          "https://fake@auth.x.ai/code", "https://x.ai:444/activate",
          "file:///activate"}) {
      auto response = device();
      response["verification_uri_complete"] = url;
      net.Replies.append({200, response});
      login.start(Subscription::Grok);
      QTRY_COMPARE(login.state()["status"], "failed");
      QVERIFY(login.browserUrl().isEmpty());
    }
    auto invalid = tokens();
    invalid["access_token"] = "not\na-bearer";
    net.Replies = {{200, device()}, {200, invalid}};
    login.start(Subscription::Grok);
    QTRY_COMPARE(login.state()["status"], "failed");
    QVERIFY(login.credential().isEmpty());
    auto oversized = device();
    oversized["device_code"] = QString(model_limits::kMaxCredentialBytes, 'x');
    net.Replies.append({200, oversized});
    login.start(Subscription::Grok);
    QTRY_COMPARE(login.state()["status"], "failed");
  }

  void rotatesOnceAcrossConsumersAndRemovesLocally() {
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    Credentials store(dir.path(), Subscription::Grok);
    QString id, error, saved;
    QVERIFY(store.store(record(1), id, error));
    QVERIFY(!Credentials(dir.path()).read(id, saved, error));
    QVERIFY(saved.isEmpty());
    const auto read = [directory = dir.path(), id] {
      Network network;
      network.Replies = {{200, tokens()}};
      const auto result =
          subscriptionAccess(Subscription::Grok, directory, id, &network);
      return qMakePair(result, network.Calls);
    };
    auto a = QtConcurrent::run(read);
    auto b = QtConcurrent::run(read);
    const auto [first, firstCalls] = a.result();
    const auto [second, secondCalls] = b.result();
    QCOMPARE(first.first, "access-secret");
    QCOMPARE(second, first);
    const auto calls = firstCalls + secondCalls;
    QCOMPARE(calls.size(), 1);
    QCOMPARE(calls.first().field("grant_type"), "refresh_token");
    QCOMPARE(calls.first().field("refresh_token"), "old+refresh/=&");
    QVERIFY(store.read(id, saved, error));
    QVERIFY(!saved.contains("old") && !saved.contains("unused-id"));
    Network network;
    network.Replies = {{503, {}}};
    QVERIFY(removeSubscriptionCredential(Subscription::Grok, dir.path(), id,
                                         &network));
    QCOMPARE(network.Calls.size(), 1);
    QCOMPARE(network.Calls.first().Request.url(),
             QUrl("https://auth.x.ai/oauth2/revoke"));
    QCOMPARE(network.Calls.first().field("token"), "refresh+secret/=&");
    QVERIFY(!store.read(id, saved, error));
  }

  void refreshFailureNeverReturnsAnExpiredBearer() {
    QTemporaryDir dir;
    Credentials store(dir.path(), Subscription::Grok);
    QString id, error, saved;
    QVERIFY(store.store(record(1), id, error));
    Network net;
    net.Replies = {
        {400, {{"error", "invalid_grant"}, {"error_description", "secret"}}}};
    const auto failure =
        subscriptionAccess(Subscription::Grok, dir.path(), id, &net);
    QVERIFY(failure.first.isEmpty() && !failure.second.isEmpty());
    QVERIFY(!failure.second.contains("secret"));
    auto refreshed = tokens();
    refreshed.remove("refresh_token");
#ifndef Q_OS_WIN
    keyring::Locked = true;
    net.Replies.append({200, refreshed});
    QVERIFY(subscriptionAccess(Subscription::Grok, dir.path(), id, &net)
                .first.isEmpty());
    keyring::Locked = false;
#endif
    net.Replies.append({200, refreshed});
    QCOMPARE(subscriptionAccess(Subscription::Grok, dir.path(), id, &net).first,
             "access-secret");
    QVERIFY(store.read(id, saved, error));
    QVERIFY(saved.contains("old+refresh/=&"));
  }

  void subscriptionCannotBeRedirectedOrExported() {
    auto profile = ModelProfile::subscriptionDefaults(Subscription::Grok);
    profile.CredentialHome = "/private/example";
    QString error;
    QVERIFY2(profile.validate(error), qPrintable(error));
    QVERIFY(profile.UseModelDefaults);
    QVERIFY(!modelRequest(profile, {}));
    QCOMPARE(profile.modelsEndpoint(), QUrl("https://api.x.ai/v1/models"));
    const auto json = profile.toJson();
    QVERIFY(!QJsonDocument(json).toJson().contains("/private"));
    const auto loaded = ModelProfile::fromJson(json, error);
    QVERIFY(loaded && loaded->Plan == Subscription::Grok &&
            loaded->CredentialHome.isEmpty());
    auto api = profile;
    api.Plan = Subscription::None;
    QVERIFY(api.identity() != profile.identity());
    for (const auto *url :
         {"http://api.x.ai/v1", "https://api.x.ai/v1/other",
          "http://localhost/v1", "https://api.x.ai.example.org/v1"}) {
      auto edited = profile;
      edited.BaseUrl = url;
      QVERIFY(!ModelProfile::fromJson(edited.toJson(), error));
      QVERIFY(!modelRequest(edited, "access-secret"));
    }
    profile.Protocol = ModelProtocol::Messages;
    QVERIFY(!modelRequest(profile, "access-secret"));
  }

  void modelAndCatalogUseOnlyTheSavedBearer() {
    QTemporaryDir dir;
    auto profile = ModelProfile::subscriptionDefaults(Subscription::Grok);
    profile.CredentialHome = dir.path();
    QString error;
    Credentials store(dir.path(), Subscription::Grok);
    QVERIFY(store.store(record(QDateTime::currentSecsSinceEpoch() + 3600),
                        profile.CredentialId, error));
    Network net;
    net.Replies = {
        {200, {{"data", QJsonArray{QJsonObject{{"id", profile.Model}}}}}},
        {200,
         QJsonDocument::fromJson(
             R"({"status":"completed","output":[{"type":"message","role":"assistant","content":[{"type":"output_text","text":"Ready"}]}]})")
             .object()}};
    ModelMetadataLookup lookup(nullptr, &net);
    QSignalSpy listed(&lookup, &ModelMetadataLookup::listed);
    lookup.start(profile, "unrelated-api-key",
                 ModelMetadataLookup::Query::List);
    QTRY_COMPARE(listed.size(), 1);
    QCOMPARE(listed[0][0].toJsonArray().size(), 1);
    ModelClient model(nullptr, &net);
    ModelTurn turn;
    int turns = 0;
    connect(&model, &ModelClient::finished, this, [&](const ModelTurn &value) {
      ++turns;
      turn = value;
    });
    model.start(profile, "unrelated-api-key", "Hello", {}, {});
    QTRY_COMPARE(turns, 1);
    QCOMPARE(turn.Text, "Ready");
    QCOMPARE(net.Calls.size(), 2);
    QCOMPARE(net.Calls[0].Request.url(), profile.modelsEndpoint());
    QCOMPARE(net.Calls[1].Request.url(), QUrl("https://api.x.ai/v1/responses"));
    const auto body = QJsonDocument::fromJson(net.Calls[1].Body).object();
    QCOMPARE(body["model"], "grok-4.7");
    QCOMPARE(body["stream"], true);
    QCOMPARE(body["store"], false);
    for (const auto &call : net.Calls) {
      QCOMPARE(call.Request.rawHeader("Authorization"), "Bearer old-access");
      QCOMPARE(call.Request.attribute(QNetworkRequest::RedirectPolicyAttribute)
                   .toInt(),
               int(QNetworkRequest::ManualRedirectPolicy));
      QVERIFY(!call.Body.contains("old-") && !call.Body.contains("unrelated"));
    }
    // A rejection is not an invitation to fall back to a paid API key.
    for (const int status : {401, 402, 403}) {
      net.Replies.append(
          {status, {{"error", QJsonObject{{"message", "old-access"}}}}});
      const auto previous = turns;
      model.start(profile, {}, "Hello", {}, {});
      QTRY_COMPARE(turns, previous + 1);
      QVERIFY(turn.Rejected && !turn.Transient &&
              !turn.Error.contains("old-access"));
      QCOMPARE(net.Calls.size(), turns + 1);
    }
    model.start(profile, {}, "Hello", {}, {});
    model.cancel();
    QVERIFY(!model.running() && turn.Cancelled);
    QThreadPool::globalInstance()->waitForDone();
    QCoreApplication::processEvents();
    QCOMPARE(net.Calls.size(), 5);
  }
};
} // namespace

QTEST_GUILESS_MAIN(SubscriptionAuthTests)
#include "SubscriptionAuthTests.moc"
