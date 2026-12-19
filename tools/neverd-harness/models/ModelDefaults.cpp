//===- ModelDefaults.cpp - Model token budgets --------------------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// Select by exact ID or declared alias. A gateway may lower either budget.
//===----------------------------------------------------------------------===//

#include "ModelDefaults.h"

#include "ModelProfile.h"

#include <QFile>
#include <QHash>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <algorithm>

namespace neverd::harness {
bool isDeepSeekServer(const QUrl &server) {
  return server.scheme() == "https" && server.host() == "api.deepseek.com" &&
         server.port(443) == 443;
}

namespace {
struct CatalogEntry {
  QString Host;
  ModelDefaults Preset;
};

// Text routes from CLIProxyAPI (see THIRD_PARTY_NOTICES.md) use the smaller
// limits for IDs shared across plans. DeepSeek's default is the Harness cap,
// distinct from the maximum: https://api-docs.deepseek.com/quick_start/pricing/
// https://github.com/deepseek-ai/deepseek-harness/tree/master/packages/llm/llm-deepseek
// Morph publishes its own per-route windows:
// https://www.morphllm.com/api/models/json
QHash<QString, CatalogEntry> readDefaults() {
  QFile file(":/harness/models/models.json");
  if (!file.open(QIODevice::ReadOnly)) {
    qWarning("Cannot open the built-in model catalog");
    return {};
  }
  const auto entries = QJsonDocument::fromJson(file.readAll()).array();
  if (entries.isEmpty())
    qWarning("Empty or invalid built-in model catalog");
  QHash<QString, CatalogEntry> result;
  for (const auto &value : entries) {
    const auto entry = value.toObject();
    const int context = entry["context_length"].toInt();
    const int maximum = entry["max_completion_tokens"].toInt();
    const int output = entry["default_output_tokens"].toInt(maximum);
    const auto name = entry["display_name"].toString();
    const bool displayOnly = entry["display_only"].toBool();
    if (displayOnly ? (name.isEmpty() || context || maximum || output)
                    : (output <= 0 || output > maximum || output >= context)) {
      qWarning("Invalid built-in model budgets: %s",
               qPrintable(entry["id"].toString()));
      continue;
    }
    const CatalogEntry route{
        entry["host"].toString(),
        {context, output, !displayOnly, name, entry["family"] == "deepseek"}};
    auto ids = entry["aliases"].toArray();
    ids.append(entry["id"]);
    for (const auto &alias : ids) {
      const auto id = alias.toString().toLower();
      if (id.isEmpty() || result.contains(id)) {
        qWarning("Invalid or duplicate built-in model: %s", qPrintable(id));
        continue;
      }
      result.insert(id, route);
    }
  }
  return result;
}
} // namespace

ModelDefaults modelDefaults(const QString &model, const QUrl &server,
                            int serverContext, int serverOutput) {
  static const auto catalog = readDefaults();
  ModelDefaults limits;
  const auto it = catalog.constFind(model.trimmed().toLower());
  // Shared spellings such as "auto" and "kimi-latest" are provider-local.
  if (it != catalog.cend() && (it->Host.isEmpty() || it->Host == server.host()))
    limits = it->Preset;
  if (!limits.Known) {
    limits.ContextTokens = ModelProfile::kDefaultContextTokens;
    limits.OutputTokens = ModelProfile::kDefaultOutputTokens;
  }
  if (serverContext > 1)
    limits.ContextTokens = limits.Known
                               ? std::min(limits.ContextTokens, serverContext)
                               : serverContext;
  if (serverOutput > 0)
    limits.OutputTokens = std::min(limits.OutputTokens, serverOutput);
  // A proxy can offer less total space than the model's normal reply.
  if (limits.OutputTokens >= limits.ContextTokens)
    limits.OutputTokens =
        std::min(ModelProfile::kDefaultOutputTokens, limits.ContextTokens / 2);
  return limits;
}
} // namespace neverd::harness
