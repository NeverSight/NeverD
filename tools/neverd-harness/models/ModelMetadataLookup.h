//===- ModelMetadataLookup.h - Server model metadata ------------*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// One bounded lookup of the server's model list or a model's context limit.
//===----------------------------------------------------------------------===//

#ifndef NEVERD_TOOLS_HARNESS_MODELS_MODELMETADATALOOKUP_H
#define NEVERD_TOOLS_HARNESS_MODELS_MODELMETADATALOOKUP_H

#include "ModelProfile.h"
#include "SubscriptionAuth.h"

#include <QJsonArray>
#include <QNetworkAccessManager>
#include <QNetworkReply>
#include <QSet>
#include <QTimer>

namespace neverd::harness {
class ModelMetadataLookup final : public QObject {
  Q_OBJECT
public:
  enum class Query { Context, List };
  explicit ModelMetadataLookup(QObject *parent = nullptr,
                               QNetworkAccessManager *pool = nullptr);
  void start(const ModelProfile &profile, const QString &key, Query query);
  void cancel();

signals:
  /// Zero means the server supplied no usable limit for the requested model.
  void resolved(int tokens, const QJsonObject &capabilities = {});
  void listed(const QJsonArray &models, const QString &error);

private:
  void authorized(const ModelProfile &profile, const QString &key);
  void fetch(bool detail, bool allowFallback);
  void readPage(const QByteArray &bytes);
  void fail(int status = 0);

  ModelAuthorization Authorization;
  QNetworkAccessManager *Network;
  QNetworkReply *Reply = nullptr;
  QNetworkRequest Request;
  QTimer Deadline;
  Query Requested = Query::Context;
  QString Model;
  QUrl ModelsUrl;
  bool GoCatalog = false;
  QJsonArray Models;
  QJsonObject Capabilities;
  QSet<QString> ModelIds;
  qint64 RemainingBytes = model_limits::kMaxResponseBytes;
};
} // namespace neverd::harness

#endif // NEVERD_TOOLS_HARNESS_MODELS_MODELMETADATALOOKUP_H
