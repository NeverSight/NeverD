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

#include <QJsonObject>
#include <QObject>
#include <QSet>
#include <QUuid>

namespace neverd::harness {
class ModelClient;
class SessionUsage final : public QObject {
  Q_OBJECT
public:
  static QJsonObject saved(const QString &directory);
  void open(const QString &directory);
  void track(ModelClient &client, bool title = false);
  const QJsonObject &totals() const { return Totals; }

signals:
  void changed();
  void storageError(const QString &error);

private:
  void save();
  QString Path;
  QJsonObject Totals;
  QSet<QUuid> Pending;
};
} // namespace neverd::harness
#endif
