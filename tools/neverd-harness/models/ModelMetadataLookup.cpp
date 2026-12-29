//===- ModelMetadataLookup.cpp - Model metadata requests ------------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// Read model IDs and limits without making a generation request.
//===----------------------------------------------------------------------===//

#include "ModelMetadataLookup.h"

#include "ModelClient.h"
#include "ModelDefaults.h"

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
  if (!window) {
    consider(model["max_input_tokens"]);
    consider(model["inputTokenLimit"]);
  }
  return window;
}

QJsonArray entriesIn(const QJsonDocument &doc) {
  if (doc.isArray())
    return doc.array();
  const auto root = doc.object();
  return root["data"].isArray() ? root["data"].toArray()
                                : root["models"].toArray();
}

// Go also lists embeddings, decision models and APIs Harness does not speak.
// Retain the protocol, never a base URL from a catalog entry.
QJsonObject goChat(const QJsonObject &entry) {
  const auto api = entry["recommended_api"].toString();
  if (entry["type"] != "chat" ||
      (api != "responses" && api != "chat-completions" && api != "messages") ||
      !entry["api"].toObject().contains(api))
    return {};
  const auto limits = entry["limit"].toObject();
  const auto reasoning =
      entry["capabilities"].toObject()["reasoning"].toObject();
  QJsonObject model{
      {"id", entry["id"]},
      {"openCodeApi", api},
      {"context_length", limits["context"]},
      {"max_output_tokens", limits["output"]},
      {"effort", QJsonObject{{"supported_levels", reasoning["effort"]}}}};
  // The workspace sends normalized PNGs. Preserve the distinction between
  // an unspecified capability and an explicitly text-only model.
  const auto inputs = entry["modalities"].toObject()["input"].toArray();
  if (!inputs.isEmpty())
    model["supports_images"] =
        inputs.contains("image/png") || inputs.contains("image");
  return model;
}

QJsonObject metadataFor(const QByteArray &bytes, const QString &model,
                        bool detail) {
  const auto doc = QJsonDocument::fromJson(bytes);
  const auto root = doc.object();
  if (root.contains("error") && !root["error"].isNull())
    return {};
  if (detail) {
    const auto entry = root["data"].isObject() ? root["data"].toObject() : root;
    if (entry.contains("id") && entry["id"] != model)
      return {};
    return entry;
  }
  const auto entries = entriesIn(doc);
  for (const auto &candidate : entries) {
    const auto entry = candidate.toObject();
    if (entry["id"] == model)
      return entry;
  }
  return {};
}
} // namespace

ModelMetadataLookup::ModelMetadataLookup(QObject *parent,
                                         QNetworkAccessManager *pool)
    : QObject(parent), Network(pool ? pool : new QNetworkAccessManager(this)) {
  Deadline.setSingleShot(true);
  connect(&Deadline, &QTimer::timeout, this, [this] { fail(); });
}

void ModelMetadataLookup::start(const ModelProfile &profile, const QString &key,
                                Query query) {
  Requested = query;
  Deadline.start(std::min(profile.TimeoutSeconds * 1000,
                          model_limits::kContextLookupTimeoutMs));
  Authorization.resolve(
      profile, key,
      [this, profile](const QString &bearer, const QString &error) {
        if (!error.isEmpty()) {
          Deadline.stop();
          if (Requested == Query::List)
            emit listed({}, error);
          else
            emit resolved(0);
          return;
        }
        authorized(profile, bearer);
      });
}

void ModelMetadataLookup::authorized(const ModelProfile &profile,
                                     const QString &key) {
  const auto request = modelRequest(profile, key);
  if (!request || (Requested == Query::Context &&
                   (profile.Model.isEmpty() || profile.Model == "." ||
                    profile.Model == ".."))) {
    fail();
    return;
  }
  Request = *request;
  Request.setRawHeader("Accept", "application/json");
  Model = profile.Model;
  ModelsUrl = profile.modelsEndpoint();
  GoCatalog = profile.Plan == Subscription::OpenCodeGo;
  // Messages exposes individual model metadata. Compatible gateways often
  // publish limits only in the catalog, including IDs containing a slash.
  const bool context = Requested == Query::Context;
  fetch(context && !GoCatalog && profile.Protocol == ModelProtocol::Messages,
        context && !GoCatalog);
}

void ModelMetadataLookup::cancel() {
  Deadline.stop();
  Authorization.cancel();
  if (Reply) {
    Reply->disconnect(this);
    Reply->abort();
    Reply->deleteLater();
    Reply = nullptr;
  }
}

void ModelMetadataLookup::fail(int status) {
  cancel();
  if (Requested == Query::Context)
    emit resolved(0, Capabilities);
  else
    emit listed({}, status ? tr("Could not fetch models (HTTP %1).").arg(status)
                           : tr("Could not fetch models. Check the API URL or "
                                "enter a model name manually."));
}

void ModelMetadataLookup::readPage(const QByteArray &bytes) {
  const auto doc = QJsonDocument::fromJson(bytes);
  const auto root = doc.object();
  if ((root.contains("error") && !root["error"].isNull()) ||
      (!doc.isArray() && !root["data"].isArray() &&
       !root["models"].isArray())) {
    fail();
    return;
  }
  const auto entries = entriesIn(doc);
  const auto previous = Models.size();
  for (const auto &candidate : entries) {
    const auto entry =
        GoCatalog ? goChat(candidate.toObject()) : candidate.toObject();
    const auto id =
        (!GoCatalog && candidate.isString() ? candidate : entry["id"])
            .toString()
            .trimmed();
    if (id.isEmpty() || id.contains('\r') || id.contains('\n') ||
        ModelIds.contains(id))
      continue;
    ModelIds.insert(id);
    QJsonObject model{{"id", id}, {"contextTokens", advertisedWindow(entry)}};
    const auto preset = modelDefaults(id, ModelsUrl);
    if (!preset.DisplayName.isEmpty())
      model["displayName"] = preset.DisplayName;
    const auto caps = ModelProfile::capabilities(entry);
    if (!caps.isEmpty())
      model["capabilities"] = caps;
    Models.append(model);
  }
  // Messages paginates by ID. Only the cursor comes from the response.
  // All pages stay on the original server and share the deadline and byte
  // limit.
  if (root["has_more"].toBool()) {
    const auto cursor = root["last_id"].toString();
    RemainingBytes -= bytes.size();
    if (cursor.isEmpty() || Models.size() == previous || RemainingBytes <= 0) {
      fail();
      return;
    }
    ModelsUrl.setQuery("after_id=" +
                           QString::fromLatin1(QUrl::toPercentEncoding(cursor)),
                       QUrl::StrictMode);
    fetch(false, false);
    return;
  }
  Deadline.stop();
  emit listed(Models,
              Models.isEmpty()
                  ? tr("No models returned. Enter a model name manually.")
                  : QString{});
}

void ModelMetadataLookup::fetch(bool detail, bool allowFallback) {
  auto url = ModelsUrl;
  if (detail)
    url.setPath(url.path(QUrl::FullyEncoded) + '/' +
                    QString::fromLatin1(QUrl::toPercentEncoding(Model)),
                QUrl::StrictMode);
  Request.setUrl(url);
  Reply = Network->get(Request);
  Reply->setReadBufferSize(RemainingBytes + 1);
  connect(Reply, &QNetworkReply::readyRead, this, [this] {
    if (Reply->bytesAvailable() > RemainingBytes)
      fail();
  });
  connect(Reply, &QNetworkReply::finished, this, [this, detail, allowFallback] {
    auto *reply = Reply;
    Reply = nullptr;
    reply->deleteLater();
    const int status =
        reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
    const bool ok = status == 200 && reply->error() == QNetworkReply::NoError &&
                    reply->bytesAvailable() <= RemainingBytes;
    if (Requested == Query::List) {
      if (ok)
        readPage(reply->readAll());
      else
        fail(status == 200 ? 0 : status);
      return;
    }
    auto metadata =
        ok ? metadataFor(reply->readAll(), Model, detail) : QJsonObject{};
    if (GoCatalog)
      metadata = goChat(metadata);
    const int tokens = advertisedWindow(metadata);
    // One endpoint may supply the response cap and the other the window.
    const auto caps = ModelProfile::capabilities(metadata);
    for (auto it = caps.begin(); it != caps.end(); ++it) {
      if (it.key() == "max_output_tokens" && Capabilities.contains(it.key()))
        Capabilities[it.key()] =
            std::min(Capabilities[it.key()].toInt(), it.value().toInt());
      else
        Capabilities[it.key()] = it.value();
    }
    // Do not follow redirects or retry authorization and rate-limit errors.
    if (!tokens && allowFallback && (ok || status == 404 || status == 405)) {
      fetch(!detail, false);
      return;
    }
    Deadline.stop();
    emit resolved(tokens, Capabilities);
  });
}
} // namespace neverd::harness
