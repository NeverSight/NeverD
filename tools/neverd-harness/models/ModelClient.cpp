//===- ModelClient.cpp - Asynchronous model requests ----------------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// Network I/O stays on Qt's event loop; authentication never enters run logs.
//===----------------------------------------------------------------------===//
#include "ModelClient.h"

#include "project/ImageStore.h"

#include <QCoreApplication>
#include <QDateTime>
#include <QDeadlineTimer>
#include <QHash>
#include <QJsonDocument>
#include <QNetworkRequest>
#include <QTimer>
#include <algorithm>
#include <limits>
#include <utility>

namespace neverd::harness {
std::optional<QNetworkRequest> modelRequest(const ModelProfile &profile,
                                            const QString &key) {
  if (profile.subscribed() &&
      (!profile.isSubscriptionEndpoint() || key.isEmpty()))
    return std::nullopt;
  if (!key.isEmpty() && !profile.carriesKeysSafely())
    return std::nullopt;
  QNetworkRequest request(profile.endpoint());
  if (profile.subscribed())
    request.setRawHeader("User-Agent", "NeverD-Harness/0.1.0");
  if (profile.Plan == Subscription::OpenCodeGo) {
    // Regular chats have a stable opaque routing ID. A standalone connection
    // check or catalog lookup is not part of the user's conversation.
    const auto session =
        profile.OpenCodeSession.isEmpty()
            ? "ses_" + QUuid::createUuid().toString(QUuid::Id128)
            : profile.OpenCodeSession;
    request.setRawHeader("x-opencode-session", session.toLatin1());
  }
  request.setAttribute(QNetworkRequest::RedirectPolicyAttribute,
                       QNetworkRequest::ManualRedirectPolicy);
  if (!key.isEmpty()) {
    const bool apiKey =
        profile.Protocol == ModelProtocol::Messages && !profile.subscribed();
    request.setRawHeader(apiKey ? "x-api-key" : "Authorization",
                         (apiKey ? key : "Bearer " + key).toUtf8());
  }
  if (profile.Protocol == ModelProtocol::Messages)
    request.setRawHeader("anthropic-version",
                         profile.AnthropicVersion.toUtf8());
  return request;
}

namespace {
// The saved credential ID is an opaque UUID, not the key. Rate limits are
// per account and model; equal IDs establish a shared account, different
// IDs don't tell us whether two sessions belong to the same account.
using CooldownKey = QPair<QPair<QString, QString>, QUrl>;
thread_local QHash<CooldownKey, QDeadlineTimer> ChatCooldowns;

CooldownKey cooldownKey(const ModelProfile &profile) {
  return {{profile.CredentialId, profile.Model},
          profile.officialDeepSeek() ? QUrl{} : profile.endpoint()};
}

QString alternateChatField(const QString &sent, const QJsonObject &response) {
  if (sent.isEmpty() || response.contains("usage") ||
      response.contains("choices") || response.contains("output"))
    return {};
  const auto error = response["error"].toObject();
  const auto param = error["param"];
  const auto code = error["code"];
  const bool unsupported =
      code == "unsupported_parameter" || code == "unknown_parameter";
  const bool generic = code.isUndefined() || code.isNull() ||
                       code == "invalid_request" ||
                       code == "invalid_request_error";
  if ((!param.isUndefined() && !param.isNull() && param != sent) ||
      (!generic && !unsupported))
    return {};
  const auto other = sent == "max_tokens"
                         ? QStringLiteral("max_completion_tokens")
                         : QStringLiteral("max_tokens");
  if (unsupported && param == sent)
    return other;
  // A generic request error needs the exact field rejection. A mention
  // in a range or context limit error cannot authorize a second POST.
  const auto message = error["message"].toString().simplified();
  if (message == QStringLiteral("Unsupported parameter: '%1' is not supported "
                                "with this model. Use '%2' instead.")
                     .arg(sent, other) ||
      message == QStringLiteral("Unrecognized request argument supplied: %1")
                     .arg(sent))
    return other;
  return {};
}

// Never try a second API after a model, credential, capacity or generation
// failure. An unqualified 404 can mean that the model itself is missing.
bool unsupportedProtocol(int status, const QJsonObject &response) {
  if ((status != 400 && status != 404 && status != 405 && status != 422) ||
      response.contains("usage") || response.contains("output") ||
      response.contains("choices") || response.contains("content"))
    return false;
  const auto error = response.value("error").toObject();
  const auto code = error.value("code");
  return code == "unsupported_endpoint" || code == "endpoint_not_found" ||
         code == "unsupported_protocol" || code == "route_not_found" ||
         (status == 405 && error.isEmpty());
}

// Retry-After is a lower bound. Ignore malformed advice, but do not
// schedule an earlier retry if a valid delay cannot fit our ms timer.
std::optional<int> retryAfterSeconds(const QNetworkReply &reply) {
  const auto value = reply.rawHeader("Retry-After").trimmed();
  if (value.isEmpty())
    return 0;
  qint64 seconds = 0;
  if (std::ranges::all_of(value, [](char c) { return c >= '0' && c <= '9'; })) {
    bool ok;
    seconds = value.toLongLong(&ok);
    if (!ok)
      return std::nullopt;
  } else {
    const auto httpDate = [](const QByteArray &header) {
      return QDateTime::fromString(
          QString::fromLatin1(header),
          QStringLiteral("ddd, dd MMM yyyy HH:mm:ss t"));
    };
    const auto deadline = httpDate(value);
    if (!deadline.isValid())
      return 0;
    // Use the server's clock when supplied. Otherwise rounding the local
    // time down to seconds avoids waking before the named instant.
    const auto date = httpDate(reply.rawHeader("Date"));
    seconds = deadline.toSecsSinceEpoch() -
              (date.isValid() ? date.toSecsSinceEpoch()
                              : QDateTime::currentSecsSinceEpoch());
  }
  if (seconds > std::numeric_limits<int>::max() / 1000)
    return std::nullopt;
  return int(std::max<qint64>(0, seconds));
}

// Statuses a provider answers with while it is overloaded or restarting.
bool transientStatus(int status) {
  return status == 408 || status == 429 || status == 500 || status == 502 ||
         status == 503 || status == 504 || status == 529;
}

} // namespace

bool transientFailure(QNetworkReply::NetworkError error) {
  switch (error) {
  case QNetworkReply::ConnectionRefusedError:
  case QNetworkReply::RemoteHostClosedError:
  // A stream the server reset or refused: HTTP/2 PROTOCOL_ERROR,
  // REFUSED_STREAM or ENHANCE_YOUR_CALM, which Qt reports as one failure.
  case QNetworkReply::ProtocolFailure:
  case QNetworkReply::TimeoutError:
  case QNetworkReply::TemporaryNetworkFailureError:
  case QNetworkReply::NetworkSessionFailedError:
  case QNetworkReply::ProxyConnectionClosedError:
  case QNetworkReply::ProxyTimeoutError:
  case QNetworkReply::UnknownNetworkError:
  case QNetworkReply::InternalServerError:
  case QNetworkReply::ServiceUnavailableError:
  case QNetworkReply::UnknownServerError:
    return true;
  default:
    return false;
  }
}

int chatCooldownMs(const ModelProfile &profile) {
  return int(ChatCooldowns.value(cooldownKey(profile)).remainingTime());
}

void recordChatCooldown(const ModelProfile &profile, int httpStatus,
                        int retryAfterSeconds) {
  if (httpStatus != 429 || retryAfterSeconds <= 0 ||
      profile.CredentialId.isEmpty() || !profile.officialDeepSeek())
    return;
  recordPreflightCooldown(profile, retryAfterSeconds);
}

void recordPreflightCooldown(const ModelProfile &profile, int seconds) {
  if (seconds <= 0)
    return;
  ChatCooldowns.removeIf([](auto it) { return it.value().hasExpired(); });
  const QDeadlineTimer until(qint64(seconds) * 1000, Qt::PreciseTimer);
  auto &current = ChatCooldowns[cooldownKey(profile)];
  if (until > current)
    current = until;
}

ModelClient::ModelClient(QObject *parent, QNetworkAccessManager *pool)
    : QObject(parent), Network(pool ? pool : new QNetworkAccessManager(this)) {
  // Sample a rolling second of decoded output, independent of network packet
  // boundaries. Two quiet samples clear the rate and suspend the timer.
  RateTimer.setInterval(model_limits::kOutputRateSampleMs);
  connect(&RateTimer, &QTimer::timeout, this, [this] {
    const Sample now{Codec->streamedBytes(), RequestClock.elapsed()};
    const auto bytes = now.Bytes - Previous.Bytes;
    const auto ms = now.Ms - Previous.Ms;
    Previous = Latest;
    Latest = now;
    if (bytes == 0)
      RateTimer.stop();
    LiveTps = ms > 0
                  ? 1000.0 * bytes / model_limits::kEstimatedBytesPerToken / ms
                  : 0;
    emit outputRateChanged();
  });
  Timer.setSingleShot(true);
  QueueDeadline.setSingleShot(true);
  QueueDeadline.setTimerType(Qt::PreciseTimer);
  connect(&Timer, &QTimer::timeout, this, &ModelClient::timeout);
  connect(&QueueDeadline, &QTimer::timeout, this, &ModelClient::timeout);
  IdleNotice.setSingleShot(true);
  IdleNotice.setTimerType(Qt::PreciseTimer);
  connect(&IdleNotice, &QTimer::timeout, this, [this] {
    ReadIdle = true;
    emit readIdleChanged(true);
  });
}
void ModelClient::watchReadProgress() {
  IdleNotice.start(model_limits::kReadIdleNoticeMs);
}
void ModelClient::timeout() {
  if (Authorization.cancel()) {
    IdleNotice.stop();
    ModelTurn turn;
    turn.TimedOut = true;
    turn.Error = tr("Model authentication timed out.");
    emit finished(turn);
    return;
  }
  if (!Reply)
    return;
  // A slow error body must not mask a 401 or a server Retry-After.
  // Abort the read but let finished() process the known HTTP status.
  if (Reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt() <
      300) {
    TimedOut = true;
    Failure = awaitingOutput()
                  ? tr("The server connected but did not start replying within "
                       "%1 seconds.")
                        .arg((RequestClock.elapsed() + 500) / 1000)
                  : tr("The model sent nothing for %1 seconds.")
                        .arg(Timer.interval() / 1000);
  }
  Reply->abort();
}
void ModelClient::start(const ModelProfile &profile, const QString &key,
                        const QString &system, const QJsonArray &history,
                        const QJsonArray &tools) {
  startRequest(profile, key,
               ProviderCodec::request(profile, system, history, tools));
}
void ModelClient::startRequest(const ModelProfile &profile, const QString &key,
                               const QJsonObject &body, bool timeDispatch) {
  Q_ASSERT(!running());
  TimeDispatch = timeDispatch;
  Streaming = false;
  if (!profile.subscribed() && profile.CredentialHome.isEmpty())
    return post(profile, key, body);
  Timer.start(profile.TimeoutSeconds * 1000);
  Authorization.resolve(
      profile, key,
      [this, profile, body](const QString &bearer, const QString &error) {
        Timer.stop();
        if (!error.isEmpty()) {
          IdleNotice.stop();
          ModelTurn turn;
          turn.Error = error;
          turn.Rejected = true;
          emit finished(turn);
          return;
        }
        post(profile, bearer, body);
      });
}

void ModelClient::post(const ModelProfile &profile, const QString &key,
                       const QJsonObject &body) {
  auto request = modelRequest(profile, key);
  if (!request) {
    Cancelled = false;
    QTimer::singleShot(0, this, [this, subscription = profile.subscribed()] {
      ModelTurn turn;
      turn.Error =
          subscription
              ? SubscriptionLogin::unavailable()
              : QCoreApplication::translate(
                    "neverd::harness::HarnessController",
                    "An API key is sent only over HTTPS, or over HTTP to this "
                    "computer. Use an HTTPS address for a remote server.");
      emit finished(turn);
    });
    return;
  }
  Key = key;
  Body.clear();
  Failure.clear();
  Cancelled = false;
  TimedOut = false;
  Codec = std::make_unique<ProviderCodec>(profile.Protocol);
  Previous = Latest = {};
  FirstProgressMs = FirstTextMs = -1;
  LastProgressAtMs = 0;
  request->setHeader(QNetworkRequest::ContentTypeHeader, "application/json");
  request->setRawHeader("Accept", "text/event-stream, application/json");
  auto wire = body;
  QString imageError;
  if (!images::materialize(ImageDirectory, profile, wire, imageError)) {
    QTimer::singleShot(0, this, [this, imageError] {
      ModelTurn turn;
      turn.Error = imageError;
      emit finished(turn);
    });
    return;
  }
  RequestClock.start();
  Reply = Network->post(*request,
                        QJsonDocument(wire).toJson(QJsonDocument::Compact));
  if (TimeDispatch) {
    PostReturnMs = RequestClock.elapsed();
    FirstSendMs = -1;
    // Qt can report more than one send for a single reply. Only the
    // first observed notification belongs to the opening wait.
    connect(
        Reply, &QNetworkReply::requestSent, this,
        [this] { FirstSendMs = RequestClock.elapsed(); },
        Qt::SingleShotConnection);
  }
  const auto id = QUuid::createUuid();
  Reply->setReadBufferSize(model_limits::kMaxEventBytes);
  connect(Reply, &QNetworkReply::readyRead, this, &ModelClient::read);
  // Inspect the actual POST, not a preference another chat may have
  // resolved while this one was in flight. Don't retain the request body.
  QString field;
  if (profile.Protocol == ModelProtocol::ChatCompletions &&
      body.contains("max_tokens") != body.contains("max_completion_tokens"))
    field = body.contains("max_tokens")
                ? QStringLiteral("max_tokens")
                : QStringLiteral("max_completion_tokens");
  connect(Reply, &QNetworkReply::finished, this, [this, profile, id, field] {
    Timer.stop();
    QueueDeadline.stop();
    IdleNotice.stop();
    ReadIdle = false;
    read();
    RateTimer.stop();
    LiveTps = 0;
    ModelTurn turn;
    const auto elapsed = RequestClock.elapsed();
    const int status =
        Reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
    bool interrupted = TimedOut || Cancelled || Codec->exceededLimit();
    if (Cancelled) {
      turn.Error = tr("Analysis cancelled.");
      turn.Cancelled = true;
    } else if (Codec->exceededLimit()) {
      turn.Error = tr("Model response exceeds the %1-byte limit.")
                       .arg(Codec->exceededLimit());
    } else if (!Failure.isEmpty()) {
      if (!Codec->error().isEmpty())
        turn = Codec->finish(Streaming, Body);
      else
        turn.Error = Failure;
    } else if (Codec->completed()) {
      // The protocol finished. Closing an outstanding HTTP read is local
      // cleanup, not a user cancellation or a transport failure.
      turn = Codec->finish(true, {});
      // abort() can deliver finished() before Qt's HTTP worker has retired
      // the closing socket. A follow-up started by our finished() signal
      // would then inherit its RemoteHostClosedError before sending a byte,
      // so it goes out through a fresh manager on a fresh connection.
      // Clearing this manager's cache instead would wait here for its HTTP
      // thread, which can itself be waiting for this thread to reset the
      // aborted reply's upload: both stall until Qt gives up after five
      // seconds. The retired manager is deleted later, and deletes its
      // replies before it waits for its thread, which ends any such wait.
      // Detach from a borrowed pool without retiring its other streams.
      const auto closing = [](const QByteArray &token) {
        return token.trimmed().compare("close", Qt::CaseInsensitive) == 0;
      };
      if (Reply->error() == QNetworkReply::OperationCanceledError &&
          std::ranges::any_of(Reply->rawHeader("Connection").split(','),
                              closing)) {
        if (Network->parent() == this)
          Network->deleteLater();
        Network = new QNetworkAccessManager(this);
      }
    } else if (status < 200 || status >= 300) {
      const auto response = QJsonDocument::fromJson(Body).object();
      const auto error = response["error"].toObject();
      turn.Rejected =
          status == 401 || status == 402 || status == 403 || status == 407;
      turn.RateLimited = status == 429;
      turn.ContextExceeded =
          (status == 400 || status == 413 || status == 422) &&
          ProviderCodec::contextExceeded(error);
      if (!turn.ContextExceeded &&
          Reply->error() != QNetworkReply::OperationCanceledError &&
          !Reply->hasRawHeader("Retry-After")) {
        if (status == 400 || status == 422)
          turn.AlternateChatField = alternateChatField(field, response);
        turn.UnsupportedProtocol =
            profile.ProtocolDefault && unsupportedProtocol(status, response);
      }
      turn.Error = QString("HTTP %1: %2")
                       .arg(status)
                       .arg(error["message"].toString(Reply->errorString()));
      if (profile.subscribed() && status == 401)
        turn.Error = SubscriptionLogin::unavailable();
      else if (profile.subscribed() && (status == 402 || status == 403))
        turn.Error = tr("%1 declined this model (HTTP %2). Check your "
                        "subscription and model access.")
                         .arg(subscriptionName(profile.Plan))
                         .arg(status);
      turn.Transient =
          status ? transientStatus(status) : transientFailure(Reply->error());
      if (turn.Transient) {
        const auto seconds = retryAfterSeconds(*Reply);
        turn.RetryAfterOverflow = !seconds.has_value();
        turn.Transient = seconds.has_value();
        turn.RetryAfterSeconds = seconds.value_or(0);
        recordChatCooldown(profile, status, turn.RetryAfterSeconds);
      }
    } else if (Reply->error() != QNetworkReply::NoError) {
      interrupted = true;
      turn.Error = Reply->errorString();
      // A truncated JSON success body may already contain an answer.
      turn.Transient = Body.isEmpty() && transientFailure(Reply->error());
    } else
      turn = Codec->finish(Streaming, Body);
    // Transport errors and cancellation can skip finish() after a usage
    // event. Do not add it twice or promote the interrupted reply to success.
    if (Streaming && !turn.Error.isEmpty() && turn.Usage.isEmpty() &&
        !Codec->streamUsage().isEmpty()) {
      turn.Usage = Codec->streamUsage();
      turn.UsageIncomplete = true;
    }
    turn.TimedOut = TimedOut;
    turn.TimedOutBeforeHeaders = TimedOut && !status;
    // A queue comment isn't a model answer. Once generation has begun
    // neither an idle timeout nor a dropped connection can replay the turn.
    if (TimedOut && !Cancelled && Body.isEmpty() &&
        (!Streaming || Codec->keepAlives()) &&
        (!status || (status >= 200 && status < 300)))
      turn.Transient = true;
    if (Streaming && Codec->started() &&
        (interrupted || turn.MalformedResponse)) {
      turn.Transient = false;
      turn.UsageIncomplete = true;
      if (Codec->plainTextStream()) {
        turn.UnfinishedTextStream = true;
        turn.Interrupted = ModelTurn::Interruption::Stream;
      }
    }
    // Neither the client's own stop nor a limit, an overflow or a cut-off
    // answer: the provider's error or a failed connection ended a stream
    // that had begun.
    turn.BrokenOff =
        Streaming && Codec->started() && !Codec->completed() && !Cancelled &&
        !TimedOut && !Codec->exceededLimit() && !turn.ContextExceeded &&
        !turn.OutputLimited && !turn.MalformedResponse &&
        !turn.Error.isEmpty() &&
        (Codec->providerFailed() || Reply->error() != QNetworkReply::NoError);
    turn.RequestMs = elapsed;
    if (TimeDispatch) {
      turn.PostReturnMs = PostReturnMs;
      turn.FirstSendMs = FirstSendMs;
      turn.FirstProgressMs = FirstProgressMs;
    }
    turn.QueueMs = FirstProgressMs < 0 ? elapsed : FirstProgressMs;
    if (FirstTextMs >= 0)
      turn.BodyMs = elapsed - FirstTextMs;
    if (!field.isEmpty() && field == profile.ChatTokenTrial &&
        turn.Error.isEmpty())
      profile.confirmChatTokenField();
    if (turn.Error.isEmpty() && !turn.Cancelled && !turn.MalformedResponse)
      profile.confirmProtocol();
    if (!Key.isEmpty())
      turn.Error.replace(Key, "[redacted]");
    Key.clear();
    Reply->deleteLater();
    Reply.clear();
    emit settled(id, profile.Protocol, turn);
    emit finished(turn);
  });
  Timer.start(profile.TimeoutSeconds * 1000);
  if (profile.deepSeekFamily())
    QueueDeadline.start(model_limits::kDeepSeekQueueMs);
  emit posted(id, profile);
}
void ModelClient::read() {
  if (!Reply || Cancelled || !Failure.isEmpty() || Codec->completed() ||
      !Reply->isOpen())
    return;
  const bool waiting = awaitingOutput();
  const auto bytes = Reply->readAll();
  if (bytes.isEmpty())
    return;
  const int status =
      Reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
  Streaming = status >= 200 && status < 300 &&
              Reply->header(QNetworkRequest::ContentTypeHeader)
                  .toString()
                  .startsWith("text/event-stream");
  if (Streaming) {
    const auto previous = Codec->progressEvents();
    const auto comments = Codec->keepAlives();
    const bool ok = Codec->feed(bytes, [this](const QString &text) {
      if (FirstTextMs < 0 && !text.isEmpty())
        FirstTextMs = RequestClock.elapsed();
      emit textDelta(text);
    });
    // Publish a timestamp, not private deltas. Provider queue comments can
    // extend a network deadline but do not count as work on the request.
    const bool progress = previous != Codec->progressEvents();
    if (progress)
      LastProgressAtMs = QDateTime::currentMSecsSinceEpoch();
    // A complete SSE response can arrive in one read. Take the sample
    // before abort() can synchronously deliver finished().
    if (FirstProgressMs < 0 && (Codec->progressEvents() || FirstTextMs >= 0))
      FirstProgressMs = FirstTextMs >= 0 ? FirstTextMs : RequestClock.elapsed();
    if (!ok || Codec->completed()) {
      Failure = Codec->error();
      if (Reply->isRunning())
        Reply->abort();
      return;
    }
    // Only DeepSeek's queue comment can extend the initial idle wait,
    // never its absolute deadline or a stall after the first output.
    if (Codec->started())
      QueueDeadline.stop();
    // Headers, SSE comments and provider keep-alives aren't progress.
    if ((ReadIdle || IdleNotice.isActive()) && progress) {
      IdleNotice.start();
      if (std::exchange(ReadIdle, false))
        emit readIdleChanged(false);
    }
    if (Timer.isActive() && (progress || (QueueDeadline.isActive() &&
                                          comments != Codec->keepAlives())))
      Timer.start();
    if (Timer.isActive() && waiting != awaitingOutput())
      emit awaitingOutputChanged();
    if (!RateTimer.isActive() &&
        (progress || Codec->streamedBytes() > Latest.Bytes)) {
      Previous.Ms = Latest.Ms = RequestClock.elapsed();
      RateTimer.start();
    }
  } else {
    QueueDeadline.stop();
    if (bytes.size() > model_limits::kMaxResponseBytes - Body.size()) {
      Failure = tr("Model response exceeds the %1-byte limit.")
                    .arg(model_limits::kMaxResponseBytes);
      if (Reply->isRunning())
        Reply->abort();
      return;
    }
    Body += bytes;
    if (Timer.isActive() && !bytes.trimmed().isEmpty() && status >= 200 &&
        status < 300)
      Timer.start();
  }
}
void ModelClient::cancel() {
  Cancelled = true;
  if (Authorization.cancel()) {
    Timer.stop();
    IdleNotice.stop();
    ModelTurn turn;
    turn.Cancelled = true;
    turn.Error = tr("Analysis cancelled.");
    emit finished(turn);
    return;
  }
  if (Reply)
    Reply->abort();
}
} // namespace neverd::harness
