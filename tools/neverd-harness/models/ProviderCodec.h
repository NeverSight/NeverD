//===- ProviderCodec.h - Model wire protocols -------------------*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// Provider-native history and complete tool calls, shared by GUI and runners.
//===----------------------------------------------------------------------===//

#ifndef NEVERD_TOOLS_HARNESS_MODELS_PROVIDERCODEC_H
#define NEVERD_TOOLS_HARNESS_MODELS_PROVIDERCODEC_H

#include "ModelProfile.h"

#include <QJsonArray>
#include <QList>
#include <QMap>
#include <functional>

namespace neverd::harness {
struct ModelToolCall {
  QString Id, Name;
  QJsonObject Arguments;
};
struct ModelTurn {
  enum class Interruption { None, Aborted, Resources, Stream, EmptyEnvelope };
  Interruption Interrupted = Interruption::None;
  QString Text, Error;
  QJsonArray Output;
  QList<ModelToolCall> Calls;
  QJsonObject Usage;
  qint64 RequestMs = 0;
  // Observed from POST, not the provider's internal queue duration.
  qint64 QueueMs = 0, BodyMs = -1;
  // Optional observations on the same clock. Unlike QueueMs, a missing
  // event stays missing, including on a non-streamed response.
  qint64 PostReturnMs = -1, FirstSendMs = -1, FirstProgressMs = -1;
  bool Cancelled = false;
  bool TimedOut = false;
  bool TimedOutBeforeHeaders = false;
  bool OutputLimited = false;
  bool ContextExceeded = false;
  // A Chat endpoint explicitly rejected the output limit *name* before
  // generation. This is not a transient error or a request to raise the cap.
  QString AlternateChatField;
  bool UnsupportedProtocol = false;
  bool Rejected = false;
  // Calls is deliberately empty on a length stop, even if a tool call
  // started. Only plain public prose may be continued as text.
  bool TextOnly = false;
  // A terminal, unambiguous empty answer. An SSE usage frame is not one.
  bool EmptyReply = false;
  // No terminal event. Only the already displayed text deltas
  // can be kept as an unfinished reply, never the provider's partial items.
  bool UnfinishedTextStream = false;
  // An undecodable response envelope, not a provider error or refusal.
  bool MalformedResponse = false;
  bool UsageIncomplete = false;
  bool InvalidToolArguments = false;
  // The request got no answer, or a status that asks to come back later.
  // The same request may be sent again; RetryAfterSeconds is the provider's
  // own pause when it named one.
  bool Transient = false;
  // The provider broke off a stream it had begun: it sent an error of its
  // own, or the connection failed, before the response completed. Nothing
  // of the turn may be used; only a caller that keeps no partial reply may
  // send the request again.
  bool BrokenOff = false;
  bool RateLimited = false;
  bool RetryAfterOverflow = false;
  int RetryAfterSeconds = 0;
  // A provider may return a revision, an alias or no model at all.
  QString ReportedModel;
  bool ReportedModelChanged = false;
  // The provider's terminal code, distinct from our run's final status.
  QString ProviderStop;
};

class ProviderCodec {
public:
  explicit ProviderCodec(ModelProtocol protocol);
  static bool contextExceeded(const QJsonObject &error);
  static QJsonObject request(const ModelProfile &profile, const QString &system,
                             const QJsonArray &history, const QJsonArray &tools,
                             QString *sentEffort = nullptr);
  static QJsonObject message(const QString &role, const QString &text);
  static void toolResults(ModelProtocol protocol, QJsonArray &history,
                          const QList<ModelToolCall> &calls,
                          const QList<QJsonObject> &results);
  // Resolve only an exact placeholder in the interrupted batch.
  static bool replaceToolResult(ModelProtocol protocol, QJsonArray &history,
                                const QString &id, const QJsonObject &before,
                                const QJsonObject &after);
  bool feed(const QByteArray &bytes, const std::function<void(QString)> &delta);
  ModelTurn finish(bool streaming, const QByteArray &body);
  QString error() const { return Error; }
  QJsonObject streamUsage() const { return Usage; }
  bool completed() const { return Completed && Error.isEmpty(); }
  bool plainTextStream() const;
  bool started() const {
    return ProgressEvents || NonTextOutput || !StopReason.isEmpty() ||
           !Blocks.isEmpty() || !Usage.isEmpty();
  }
  // The provider sent an error event or a failed response in the stream.
  bool providerFailed() const { return ProviderFailed; }
  quint64 keepAlives() const { return KeepAlives; }
  qint64 exceededLimit() const { return ExceededLimit; }
  quint64 progressEvents() const { return ProgressEvents; }
  qint64 streamedBytes() const { return StreamedBytes; }

private:
  bool exceed(qint64 limit);
  bool inconsistentStream(const char *reason = "event order");
  bool publicPart(const QJsonObject &event, const QJsonValue &text, bool done);
  bool matchesPublicText(const QJsonObject &response);
  bool event(const QByteArray &data, const std::function<void(QString)> &delta);
  ModelTurn decode(const QJsonObject &object);
  ModelProtocol Protocol;
  QByteArray Buffer, EventData;
  bool FirstLine = true, SkipLF = false;
  QString Error, StopReason, StreamModel, StreamId;
  qint64 ChoiceIndex = -1;
  bool ModelChanged = false;
  QJsonObject Final, Usage;
  QString Text, Reasoning;
  // Only public text, in display order. Never allocate by a wire index.
  struct ResponsePart {
    int Output, Content;
    QString Item, Value;
    bool Done;
  };
  QList<ResponsePart> Parts;
  bool IncompleteItem = false;
  qint64 IdleBytes = 0;
  qint64 LastSequence = -1;
  QMap<int, QJsonObject> Blocks;
  QMap<int, QString> Arguments;
  bool Completed = false;
  bool NonTextOutput = false;
  bool AmbiguousChat = false;
  bool InterruptedChat = false;
  bool MalformedResponse = false;
  bool ProviderFailed = false;
  quint64 ProgressEvents = 0, KeepAlives = 0;
  qint64 WireBytes = 0, StreamedBytes = 0, DecodedBytes = 0, ExceededLimit = 0;
};
} // namespace neverd::harness
#endif // NEVERD_TOOLS_HARNESS_MODELS_PROVIDERCODEC_H
