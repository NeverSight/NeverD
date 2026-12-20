//===- SessionUsage.cpp - Conversation request totals ---------------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// Aggregate and append-only receipt detail per conversation. A POST starts
/// with unknown usage; only its matching network completion can settle it. If
/// the app exits, that request stays unknown, never free or automatically
/// replayed.
//===----------------------------------------------------------------------===//
#include "SessionUsage.h"

#include "Config.h"
#include "ContextUsage.h"
#include "models/ModelClient.h"
#include "project/ProjectStore.h"

#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonDocument>
#include <QMap>
#include <cmath>
#include <limits>

namespace neverd::harness {
namespace {
QString usageFile(const QString &directory) {
  return QDir(directory).filePath("router/session-usage.json");
}

QJsonObject unavailable() { return {{"unavailable", true}}; }

QString ledger(const QString &file) {
  return QFileInfo(file).dir().filePath("usage-receipts.jsonl");
}

// Match an explicitly quoted rate only to this provider, account and
// model. Neither endpoint paths nor credential references leave the profile.
QJsonObject route(ModelProfile profile) {
  profile.ReasoningEffort.clear();
  return {{"provider", profile.endpoint().host()},
          {"model", profile.Model},
          {"protocol", profile.protocolName()},
          {"route", profile.identity()}};
}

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
    emit storageError(
        error.isEmpty() ? tr("Session usage overflow: %1").arg(Path) : error);
  }
  emit changed();
}

void SessionUsage::record(const QJsonObject &line) {
  QFile file(ledger(Path));
  const auto bytes = QJsonDocument(line).toJson(QJsonDocument::Compact) + '\n';
  if (!file.open(QIODevice::WriteOnly | QIODevice::Append) ||
      file.write(bytes) != bytes.size() || !file.flush())
    emit storageError(file.errorString());
}

void SessionUsage::track(ModelClient &client, const QString &run,
                         const QString &purpose,
                         std::function<QString()> phase) {
  connect(&client, &ModelClient::posted, this,
          [this, run, purpose, phase](const QUuid &id,
                                      const ModelProfile &profile) {
            if (Totals.contains("unavailable") || Pending.contains(id))
              return;
            const auto requests = Totals.value("requests").toInteger();
            if (requests == std::numeric_limits<qint64>::max()) {
              Totals = unavailable();
            } else {
              Totals["requests"] = requests + 1;
              Totals["unknown"] = Totals.value("unknown").toInteger() + 1;
              Totals["titles"] =
                  Totals.value("titles").toInteger() + (purpose == "title");
              Pending.insert(id, requests + 1);
              // A shared client may post a judgment to a different model.
              // Never price that request at the answer model's tariff.
              auto row = route(profile);
              row["post"] = requests + 1;
              row["run"] = run;
              row["purpose"] = purpose;
              row["phase"] = phase ? phase() : purpose;
              row["utc"] =
                  QDateTime::currentDateTimeUtc().toString(Qt::ISODateWithMs);
              record(row);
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
        const auto number = Pending.take(id);
        if (!number || Totals.contains("unavailable"))
          return;
        if (turn.OutputLimited)
          Totals["cutoffs"] = Totals.value("cutoffs").toInteger() + 1;
        else if (turn.Cancelled || !turn.Error.isEmpty())
          Totals["failed"] = Totals.value("failed").toInteger() + 1;
        ContextUsage measured;
        measured.observe(protocol, turn.Usage, {});
        QJsonObject row{
            {"settled", number},
            {"status", turn.Cancelled         ? "cancelled"
                       : turn.OutputLimited   ? "cutoff"
                       : turn.Error.isEmpty() ? "completed"
                                              : "failed"},
            {"complete", measured.Measured && !turn.UsageIncomplete}};
        if (measured.Measured) {
          row["input"] = measured.Input;
          row["output"] = measured.Output;
          // Cache creation has provider-specific TTL prices. Do not charge
          // it as an ordinary miss or add cached tokens twice.
          const auto writes =
              protocol == ModelProtocol::Messages
                  ? turn.Usage["cache_creation_input_tokens"].toInteger()
                  : 0;
          if (writes)
            row["cacheWrite"] = writes;
          if (measured.CacheReported) {
            row["hit"] = measured.Cached;
            row["miss"] = measured.Input - measured.Cached - writes;
          }
        }
        record(row);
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

// Read on explicit inspection only. Do not rewrite a growing journal or
// send conversation-sized data on every streaming update.
QVariantMap SessionUsage::report(const QString &directory,
                                 const ModelProfile &profile,
                                 const QVariantMap &tariff) {
  const auto totals = saved(directory);
  const QVariantMap invalid{{"unavailable", true}};
  if (directory.isEmpty() || totals.contains("unavailable"))
    return invalid;
  const auto active = route(profile);
  QDate start;
  double hit = 0, miss = 0, output = 0;
  if (!tariff.isEmpty()) {
    const auto price = [&](const char *key, double &value) {
      bool ok = false;
      value = tariff.value(key).toString().toDouble(&ok);
      return ok && value >= 0 && std::isfinite(value);
    };
    start = QDate::fromString(tariff.value("from").toString(), Qt::ISODate);
    if (!start.isValid() ||
        tariff.value("route").toString() != active["route"].toString() ||
        !price("hit", hit) || !price("miss", miss) || !price("output", output))
      return {{"invalidTariff", true}};
  }

  const auto requests = totals["requests"].toInteger();
  QMap<qint64, QJsonObject> rows;
  QFile file(ledger(usageFile(directory)));
  if (file.exists()) {
    if (!file.open(QIODevice::ReadOnly) || file.size() > kMaxStateBytes)
      return invalid;
    while (!file.atEnd()) {
      const auto line = file.readLine();
      const auto row = QJsonDocument::fromJson(line).object();
      const bool settled = row.contains("settled");
      const auto n = row[settled ? "settled" : "post"].toInteger();
      if (n < 1 || n > requests || !line.endsWith('\n'))
        return invalid;
      if (!settled) {
        if (rows.contains(n) || QUuid(row["run"].toString()).isNull() ||
            !QDateTime::fromString(row["utc"].toString(), Qt::ISODateWithMs)
                 .isValid())
          return invalid;
        QJsonObject item{{"post", n}, {"status", "unknown"}};
        for (const auto key : {"run", "purpose", "phase", "utc", "provider",
                               "protocol", "model", "route"}) {
          if (!row[key].isString())
            return invalid;
          item[key] = row[key];
        }
        rows.insert(n, item);
        continue;
      }
      if (!rows.contains(n) || rows.value(n)["status"] != "unknown" ||
          !row["complete"].isBool() ||
          !QStringList{"cancelled", "completed", "failed", "cutoff"}.contains(
              row["status"].toString()))
        return invalid;
      auto &item = rows[n];
      item["status"] = row["status"];
      item["complete"] = row["complete"];
      for (const auto key : {"hit", "miss", "cacheWrite", "input", "output"})
        if (row.contains(key)) {
          if (row[key].toInteger(-1) < 0)
            return invalid;
          item[key] = row[key];
        }
      const auto input = row["input"].toInteger();
      const auto writes = row["cacheWrite"].toInteger();
      if (row.contains("input") != row.contains("output") ||
          (row["complete"].toBool() && !row.contains("input")) ||
          writes > input || row.contains("hit") != row.contains("miss") ||
          (row.contains("hit") &&
           input - writes - row["hit"].toInteger() != row["miss"].toInteger()))
        return invalid;
    }
    if (file.error() != QFileDevice::NoError)
      return invalid;
  }

  // A missing split can only establish the cheaper input rate. Missing
  // usage, unpriced writes and pre-ledger requests never become free POSTs.
  const auto unassigned = requests - rows.size();
  QVariantList posts, turns;
  QHash<QString, qsizetype> byRun;
  QVariantMap session{{"unknown", unassigned},
                      {"requests", requests},
                      {"unassigned", unassigned}};
  for (const auto &row : std::as_const(rows)) {
    auto item = row.toVariantMap();
    const auto run = row["run"].toString();
    if (!byRun.contains(run)) {
      byRun.insert(run, turns.size());
      turns.append(QVariantMap{{"run", run}, {"utc", row["utc"].toString()}});
    }
    const auto index = byRun.value(run);
    auto turn = turns.at(index).toMap();
    turn["requests"] = turn.value("requests").toInt() + 1;
    const bool priced =
        start.isValid() && row["route"] == active["route"] &&
        QDateTime::fromString(row["utc"].toString(), Qt::ISODateWithMs)
                .date() >= start &&
        row.contains("input");
    const bool known =
        priced && row["complete"].toBool() && !row.contains("cacheWrite") &&
        (row.contains("hit") || row["input"] == 0 || hit == miss);
    double amount = 0;
    if (priced) {
      const auto in =
          row.contains("hit")
              ? hit * row["hit"].toInteger() + miss * row["miss"].toInteger()
              : std::min(hit, miss) *
                    (row["input"].toInteger() - row["cacheWrite"].toInteger());
      amount = (in + output * row["output"].toInteger()) / 1000000;
      item["lowerUSD"] = amount;
    }
    item["unknown"] = !known;
    posts.append(item);
    for (auto *summary : {&session, &turn}) {
      for (auto key : {"input", "output", "hit", "miss", "cacheWrite"}) {
        if (!row.contains(key))
          continue;
        const auto before = summary->value(key).toLongLong();
        if (row[key].toInteger() > std::numeric_limits<qint64>::max() - before)
          return invalid;
        summary->insert(key, before + row[key].toInteger());
      }
      (*summary)["unknown"] = summary->value("unknown").toLongLong() + !known;
      if (priced) {
        const double sum = summary->value("lowerUSD").toDouble() + amount;
        if (!std::isfinite(sum))
          return QVariantMap{{"invalidTariff", true}};
        (*summary)["lowerUSD"] = sum;
      }
    }
    turns[index] = turn;
  }
  return {{"version", 1},
          {"active", active.toVariantMap()},
          {"tariffUSDPerMillion", tariff},
          {"session", session},
          {"turns", turns},
          {"posts", posts}};
}
} // namespace neverd::harness
