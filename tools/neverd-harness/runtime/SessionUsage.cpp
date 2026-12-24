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
#include <QTimeZone>
#include <cmath>
#include <iterator>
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

// Intervals are half-open in UTC. Look up the price at POST, not settlement
// or report time. A gap in a schedule is an unknown price, never a default.
struct Quote {
  QString Revision;
  QDateTime Until;
  double Hit = 0, Miss = 0, Output = 0, Write = -1;
};
using Schedule = QHash<QString, QMap<QDateTime, Quote>>;

bool readTariff(const QVariantMap &tariff, const QString &active,
                Schedule &schedule) {
  if (tariff.isEmpty())
    return true;
  const bool dated = tariff.contains("version") || tariff.contains("rates");
  const auto rates =
      dated ? tariff.value("rates").toList() : QVariantList{tariff};
  if (dated && (QJsonValue::fromVariant(tariff.value("version")) != 2 ||
                rates.isEmpty()))
    return false;
  for (const auto &entry : rates) {
    const auto fields = entry.toMap();
    const auto key = fields.value("route").toString();
    if (key.isEmpty() || (!dated && key != active))
      return false;
    const auto price = [&](const char *name, double &value) {
      bool ok = false;
      value = fields.value(name).toString().toDouble(&ok);
      return ok && value >= 0 && std::isfinite(value);
    };
    Quote quote;
    if (!price("hit", quote.Hit) || !price("miss", quote.Miss) ||
        !price("output", quote.Output))
      return false;
    QDateTime from;
    if (dated) {
      const auto utc = [&](const char *name) {
        const auto text = fields.value(name).toString();
        return text.endsWith('Z')
                   ? QDateTime::fromString(text, Qt::ISODateWithMs)
                   : QDateTime{};
      };
      from = utc("from");
      quote.Until = utc("until");
      quote.Revision = fields.value("revision").toString().trimmed();
      if (quote.Revision.isEmpty() || !quote.Until.isValid() ||
          quote.Until <= from ||
          (fields.contains("cacheWrite") && !price("cacheWrite", quote.Write)))
        return false;
    } else {
      const auto date =
          QDate::fromString(fields.value("from").toString(), Qt::ISODate);
      from = date.startOfDay(QTimeZone::UTC);
    }
    auto &times = schedule[key];
    const auto next = times.lowerBound(from);
    if (!from.isValid() || (next != times.end() && next.key() < quote.Until) ||
        (next != times.begin() && std::prev(next)->Until > from))
      return false;
    times.insert(from, quote);
  }
  return true;
}

const Quote *priceAt(const Schedule &schedule, const QJsonObject &post) {
  const auto route = schedule.constFind(post["route"].toString());
  if (route == schedule.cend())
    return nullptr;
  const auto stamp =
      QDateTime::fromString(post["utc"].toString(), Qt::ISODateWithMs);
  auto at = route->upperBound(stamp);
  if (at == route->cbegin())
    return nullptr;
  --at;
  return at->Until.isValid() && stamp >= at->Until ? nullptr : &at.value();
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
          if (protocol == ModelProtocol::Messages &&
              turn.Usage.contains("cache_creation_input_tokens"))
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
  Schedule schedule;
  if (!readTariff(tariff, active["route"].toString(), schedule))
    return {{"invalidTariff", true}};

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
    const auto *rate = priceAt(schedule, row);
    const bool priced = rate && row.contains("input");
    const auto writes = row["cacheWrite"].toInteger();
    const bool known =
        priced && row["complete"].toBool() &&
        (row["protocol"] != "messages" || row.contains("cacheWrite")) &&
        (!writes || rate->Write >= 0) &&
        (row.contains("hit") || row["input"] == writes ||
         rate->Hit == rate->Miss);
    double amount = 0;
    if (priced) {
      const auto in = row.contains("hit")
                          ? rate->Hit * row["hit"].toInteger() +
                                rate->Miss * row["miss"].toInteger()
                          : std::min(rate->Hit, rate->Miss) *
                                (row["input"].toInteger() - writes);
      // Output already includes reasoning. Sum every POST, including
      // abandoned previews, retries and attempts that never delivered.
      amount = (in + rate->Output * row["output"].toInteger() +
                std::max(0.0, rate->Write) * writes) /
               1000000;
      item["lowerUSD"] = amount;
      if (!rate->Revision.isEmpty())
        item["priceRevision"] = rate->Revision;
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
  session["priced"] = requests - session["unknown"].toLongLong();
  return {{"version", 1},
          {"active", active.toVariantMap()},
          {"tariffUSDPerMillion", tariff},
          {"session", session},
          {"turns", turns},
          {"posts", posts}};
}
} // namespace neverd::harness
