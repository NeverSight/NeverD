//===- SessionUsage.cpp - Conversation request totals ---------------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// One small aggregate per conversation. A POST starts with unknown usage;
/// only its matching network completion can settle it. If the app exits,
/// that request stays unknown, never free or automatically replayed.
//===----------------------------------------------------------------------===//
#include "SessionUsage.h"

#include "ContextUsage.h"
#include "models/ModelClient.h"
#include "project/ProjectStore.h"

#include <QDir>
#include <QFileInfo>
#include <limits>

namespace neverd::harness {
namespace {
QString usageFile(const QString &directory) {
  return QDir(directory).filePath("router/session-usage.json");
}

QJsonObject unavailable() { return {{"unavailable", true}}; }
} // namespace

QJsonObject SessionUsage::saved(const QString &directory) {
  const auto file = usageFile(directory);
  if (directory.isEmpty() || !QFileInfo::exists(file))
    return {};
  QJsonObject doc;
  QString error;
  if (!ProjectStore::readJson(file, doc, error) || doc["version"] != 1)
    return unavailable();
  const auto requests = doc["requests"].toInteger(-1);
  if (requests < 1)
    return unavailable();
  QJsonObject totals{{"requests", requests}};
  for (auto key : {"titles", "unknown", "failed", "cutoffs"}) {
    const auto count = doc[key].toInteger(-1);
    if (count < 0 || count > requests)
      return unavailable();
    totals[key] = count;
  }
  if (doc.contains("input") || doc.contains("output") ||
      totals["unknown"].toInteger() < requests) {
    for (auto key : {"input", "output"}) {
      const auto count = doc[key].toInteger(-1);
      if (count < 0)
        return unavailable();
      totals[key] = count;
    }
  }
  return totals;
}

void SessionUsage::open(const QString &directory) {
  Pending.clear();
  Path = usageFile(directory);
  Totals = saved(directory);
}

void SessionUsage::save() {
  auto doc = Totals;
  doc["version"] = 1;
  QString error;
  if (Totals.contains("unavailable") ||
      !ProjectStore::writeJson(Path, doc, error)) {
    Totals = unavailable();
    emit storageError(error.isEmpty() ? "Session usage overflow: " + Path
                                      : error);
  }
  emit changed();
}

void SessionUsage::track(ModelClient &client, bool title) {
  connect(&client, &ModelClient::posted, this, [this, title](const QUuid &id) {
    if (Totals.contains("unavailable") || Pending.contains(id))
      return;
    Pending.insert(id);
    const auto requests = Totals.value("requests").toInteger();
    if (requests == std::numeric_limits<qint64>::max()) {
      Totals = unavailable();
    } else {
      Totals["requests"] = requests + 1;
      Totals["unknown"] = Totals.value("unknown").toInteger() + 1;
      Totals["titles"] = Totals.value("titles").toInteger() + title;
      if (!requests) {
        Totals["failed"] = 0;
        Totals["cutoffs"] = 0;
      }
    }
    save();
  });
  connect(
      &client, &ModelClient::settled, this,
      [this](const QUuid &id, ModelProtocol protocol, const ModelTurn &turn) {
        if (!Pending.remove(id) || Totals.contains("unavailable"))
          return;
        if (turn.OutputLimited)
          Totals["cutoffs"] = Totals.value("cutoffs").toInteger() + 1;
        else if (turn.Cancelled || !turn.Error.isEmpty())
          Totals["failed"] = Totals.value("failed").toInteger() + 1;
        ContextUsage measured;
        measured.observe(protocol, turn.Usage, {});
        if (measured.Measured) {
          const auto input = Totals.value("input").toInteger();
          const auto output = Totals.value("output").toInteger();
          const auto max = std::numeric_limits<qint64>::max();
          if (measured.Input > max - input || measured.Output > max - output) {
            Totals = unavailable();
          } else {
            Totals["input"] = input + measured.Input;
            Totals["output"] = output + measured.Output;
            if (!turn.UsageIncomplete)
              Totals["unknown"] = Totals.value("unknown").toInteger() - 1;
          }
        }
        save();
      });
}
} // namespace neverd::harness
