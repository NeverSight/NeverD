//===- ModelContextLookup.cpp - Model metadata requests
//--------------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// Read limits from the configured server without making a generation request.
//===----------------------------------------------------------------------===//

#include "ModelContextLookup.h"

#include "ModelClient.h"

#include <QJsonArray>
#include <QJsonDocument>
#include <algorithm>

namespace neverd::harness {
namespace {
int advertisedWindow(const QJsonObject &model) {
  // max_tokens and max_completion_tokens limit the response, not the window.
  // A routed provider may impose a lower limit than the underlying model.
  int window = 0;
  const auto consider = [&window](const QJsonValue &value) {
    const int tokens = value.toInt();
    if (tokens > 0)
      window = window ? std::min(window, tokens) : tokens;
  };
  for (const auto *key :
       {"context_length", "context_window", "max_model_len",
        "max_context_length", "max_context_tokens", "context_window_size"})
    consider(model[key]);
  consider(model["top_provider"].toObject()["context_length"]);
  // When only an input window is advertised, still reserve the user's
  // output allowance within it. Never inflate a limit by adding output.
  if (!window)
    consider(model["max_input_tokens"]);
  return window;
}

int windowFor(const QByteArray &bytes, const QString &model, bool detail) {
  const auto doc = QJsonDocument::fromJson(bytes);
  const auto root = doc.object();
  if (root.contains("error") && !root["error"].isNull())
    return 0;
  if (detail) {
    const auto entry = root["data"].isObject() ? root["data"].toObject() : root;
    if (entry.contains("id") && entry["id"] != model)
      return 0;
    return advertisedWindow(entry);
  }
  const auto entries = doc.isArray()            ? doc.array()
                       : root["data"].isArray() ? root["data"].toArray()
                                                : root["models"].toArray();
  for (const auto &candidate : entries) {
    const auto entry = candidate.toObject();
    if (entry["id"] == model)
      return advertisedWindow(entry);
  }
  return 0;
}
} // namespace

ModelContextLookup::ModelContextLookup(QObject *parent) : QObject(parent) {
  Deadline.setSingleShot(true);
  connect(&Deadline, &QTimer::timeout, this, [this] {
    cancel();
    emit resolved(0);
  });
}

void ModelContextLookup::start(const ModelProfile &profile,
                               const QString &key) {
  const auto request = modelRequest(profile, key);
  if (!request || profile.Model.isEmpty() || profile.Model == "." ||
      profile.Model == "..") {
    emit resolved(0);
    return;
  }
  Request = *request;
  Request.setRawHeader("Accept", "application/json");
  Model = profile.Model;
  ModelsUrl = profile.modelsEndpoint();
  Deadline.start(std::min(profile.TimeoutSeconds * 1000,
                          model_limits::kContextLookupTimeoutMs));
  // Messages exposes individual model metadata. Compatible gateways often
  // publish limits only in the catalog, including IDs containing a slash.
  fetch(profile.Protocol == ModelProtocol::Messages, true);
}

void ModelContextLookup::cancel() {
  Deadline.stop();
  if (Reply) {
    Reply->disconnect(this);
    Reply->abort();
    Reply->deleteLater();
    Reply = nullptr;
  }
}

void ModelContextLookup::fetch(bool detail, bool allowFallback) {
  auto url = ModelsUrl;
  if (detail)
    url.setPath(url.path(QUrl::FullyEncoded) + '/' +
                    QString::fromLatin1(QUrl::toPercentEncoding(Model)),
                QUrl::StrictMode);
  Request.setUrl(url);
  Reply = Network.get(Request);
  Reply->setReadBufferSize(model_limits::kMaxResponseBytes + 1);
  connect(Reply, &QNetworkReply::readyRead, this, [this] {
    if (Reply->bytesAvailable() > model_limits::kMaxResponseBytes) {
      cancel();
      emit resolved(0);
    }
  });
  connect(Reply, &QNetworkReply::finished, this, [this, detail, allowFallback] {
    auto *reply = Reply;
    Reply = nullptr;
    reply->deleteLater();
    const int status =
        reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
    const bool ok = status == 200 && reply->error() == QNetworkReply::NoError &&
                    reply->bytesAvailable() <= model_limits::kMaxResponseBytes;
    const int tokens = ok ? windowFor(reply->readAll(), Model, detail) : 0;
    // Do not follow redirects or retry authorization and rate-limit errors.
    if (!tokens && allowFallback && (ok || status == 404 || status == 405)) {
      fetch(!detail, false);
      return;
    }
    Deadline.stop();
    emit resolved(tokens);
  });
}
} // namespace neverd::harness
