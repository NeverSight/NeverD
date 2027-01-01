//===- ModelClient.h - Asynchronous model requests --------------*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// One cancellable HTTP request; no retries or credential-bearing redirects.
/// A failed turn says whether sending it again can help; the loop decides.
//===----------------------------------------------------------------------===//
#ifndef NEVERD_TOOLS_HARNESS_MODELS_MODELCLIENT_H
#define NEVERD_TOOLS_HARNESS_MODELS_MODELCLIENT_H
#include "ProviderCodec.h"
#include "SubscriptionAuth.h"

#include <QElapsedTimer>
#include <QNetworkAccessManager>
#include <QNetworkReply>
#include <QNetworkRequest>
#include <QPointer>
#include <QTimer>
#include <QUuid>
#include <memory>
#include <optional>

namespace neverd::harness {
/// Build the shared authentication and redirect policy for this profile.
std::optional<QNetworkRequest> modelRequest(const ModelProfile &profile,
                                            const QString &key);

/// Explicit server minimum shared by chats on this Qt event loop. Never
/// infer a common account across credentials, models or proxy routes.
int chatCooldownMs(const ModelProfile &profile);
/// Whether a request that failed with \p error got no answer because the
/// connection broke or never opened, so the same request may go out again.
/// A wrong host name or a failed TLS handshake is a setting to correct, not
/// a moment to wait out. A stream that had started is never replayed.
bool transientFailure(QNetworkReply::NetworkError error);
void recordChatCooldown(const ModelProfile &profile, int httpStatus,
                        int retryAfterSeconds);
// An optional summary must not bypass Retry-After by sending the main
// question or switching conversations on the same route.
void recordPreflightCooldown(const ModelProfile &profile, int seconds);

class ModelClient final : public QObject {
  Q_OBJECT
public:
  // A shared pool must outlive the client. Use one only for concurrent
  // requests in the same run, with the same provider and credentials.
  explicit ModelClient(QObject *parent = nullptr,
                       QNetworkAccessManager *pool = nullptr);
  void start(const ModelProfile &profile, const QString &key,
             const QString &system, const QJsonArray &history,
             const QJsonArray &tools);
  void startRequest(const ModelProfile &profile, const QString &key,
                    const QJsonObject &body, bool timeDispatch = false);
  void setImageDirectory(const QString &directory) {
    ImageDirectory = directory;
  }
  /// End the wait, preserving a rejection already received in HTTP headers.
  void timeout();
  void cancel();
  // Optional soft notification. Never extends the request or idle deadlines.
  void watchReadProgress();
  bool running() const { return Authorization.pending() || !Reply.isNull(); }
  bool streamingText() const {
    return running() && Streaming && Codec->plainTextStream();
  }
  bool awaitingOutput() const {
    return running() && Streaming && Codec->progressEvents() == 0;
  }
  double liveTps() const { return LiveTps; }
  qint64 lastProgressAtMs() const { return LastProgressAtMs; }
signals:
  // Only actual POSTs have a local ID. Settle before finished() can
  // start the next request, even on failure or cancellation.
  void posted(const QUuid &id, const ModelProfile &profile);
  void settled(const QUuid &id, ModelProtocol protocol, const ModelTurn &turn);
  void awaitingOutputChanged();
  void readIdleChanged(bool idle);
  void outputRateChanged();
  void textDelta(const QString &text);
  void finished(const neverd::harness::ModelTurn &turn);

private:
  void post(const ModelProfile &profile, const QString &key,
            const QJsonObject &body);
  ModelAuthorization Authorization;
  void read();
  // Replaced, not cleared, when a server closes the connection of a stream
  // this client ended: see the reply's finished handler.
  QNetworkAccessManager *Network;
  QString ImageDirectory;
  QPointer<QNetworkReply> Reply;
  QTimer Timer, QueueDeadline;
  QTimer IdleNotice;
  bool ReadIdle = false;
  QTimer RateTimer;
  QElapsedTimer RequestClock;
  bool TimeDispatch = false;
  qint64 PostReturnMs = -1, FirstSendMs = -1;
  qint64 FirstProgressMs = -1, FirstTextMs = -1;
  qint64 LastProgressAtMs = 0;
  struct Sample {
    qint64 Bytes = 0, Ms = 0;
  } Previous, Latest;
  double LiveTps = 0;
  std::unique_ptr<ProviderCodec> Codec;
  QByteArray Body;
  QString Key, Failure;
  bool Streaming = false, Cancelled = false, TimedOut = false;
};
} // namespace neverd::harness
#endif // NEVERD_TOOLS_HARNESS_MODELS_MODELCLIENT_H
