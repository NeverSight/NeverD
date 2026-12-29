//===- Collaboration.h - Explicit project channel -----------*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// Standalone desktop inbox. Never a tool, model input or edit authority.
//===----------------------------------------------------------------------===//

#ifndef NEVERD_TOOLS_HARNESS_RUNTIME_COLLABORATION_H
#define NEVERD_TOOLS_HARNESS_RUNTIME_COLLABORATION_H

#include <QJsonObject>
#include <QNetworkAccessManager>
#include <QObject>
#include <QTimer>
#include <QUrl>
#include <QVariantMap>

namespace neverd::harness {

class Collaboration final : public QObject {
  Q_OBJECT
public:
  explicit Collaboration(QObject *parent);
  ~Collaboration() override;

  bool start(const QVariantMap &request, const QString &directory,
             const QString &project);
  bool apply(const QVariantMap &request);
  QVariantMap view() const;
  bool matches(const QVariantMap &request) const;

signals:
  void changed();

private:
  QNetworkAccessManager Network;
  QTimer Poll;
  QNetworkReply *Active = nullptr;
  QUrl Endpoint;
  QString Server, Channel, Connection, Board, Actor, Owner, CursorPath;
  QByteArray Token, CursorScope, Pending, Key;
  QVariantList Messages;
  QString Mode, Issue;
  qint64 Latest = 0, Seen = 0;
  bool More = false, Busy = false;
  int Sent = 0;

  void cancel();
  void fetch(const QString &mode, qint64 before = 0);
  void submit();
  void handle(QNetworkReply *reply, const QString &mode, qint64 cursor);
  bool receive(const QJsonObject &page, const QString &mode, qint64 cursor);
  bool prepare(const QVariantMap &request);
};
} // namespace neverd::harness

#endif // NEVERD_TOOLS_HARNESS_RUNTIME_COLLABORATION_H
