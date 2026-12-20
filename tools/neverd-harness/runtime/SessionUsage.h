//===- SessionUsage.h - Conversation request totals ------------*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// Count model POSTs independently of context size and reply attribution.
//===----------------------------------------------------------------------===//
#ifndef NEVERD_TOOLS_HARNESS_RUNTIME_SESSIONUSAGE_H
#define NEVERD_TOOLS_HARNESS_RUNTIME_SESSIONUSAGE_H

#include <QHash>
#include <QJsonObject>
#include <QObject>
#include <QUuid>
#include <QVariantMap>
#include <functional>

namespace neverd::harness {
class ModelClient;
struct ModelProfile;
class SessionUsage final : public QObject {
  Q_OBJECT
public:
  static QJsonObject saved(const QString &directory);
  void open(const QString &directory);
  void track(ModelClient &client, const ModelProfile &profile,
             const QString &run, const QString &purpose,
             std::function<QString()> phase = {});
  static QVariantMap report(const QString &directory,
                            const ModelProfile &profile,
                            const QVariantMap &tariff);
  const QJsonObject &totals() const { return Totals; }

signals:
  void changed();
  void storageError(const QString &error);

private:
  void save();
  QString Path;
  QJsonObject Totals;
  QHash<QUuid, qint64> Pending;
  void record(const QJsonObject &line);
};
} // namespace neverd::harness
#endif
