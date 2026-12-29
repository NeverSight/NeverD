//===- SubscriptionAuth.h - Device authorization ----------------*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// Interactive device authorization and private request-time token rotation.
//===----------------------------------------------------------------------===//

#ifndef NEVERD_TOOLS_HARNESS_MODELS_SUBSCRIPTIONAUTH_H
#define NEVERD_TOOLS_HARNESS_MODELS_SUBSCRIPTIONAUTH_H

#include "Subscription.h"

#include <QFutureWatcher>
#include <QJsonObject>
#include <QObject>
#include <QPair>
#include <QString>
#include <QTimer>
#include <QVariantMap>
#include <functional>

class QNetworkAccessManager;
class QNetworkReply;

namespace neverd::harness {
struct ModelProfile;

/// One attempt, owned by the workspace, not by a conversation or the GUI.
/// Only state() may cross stdio. Approval is staged until the user saves.
class SubscriptionLogin final : public QObject {
  Q_OBJECT
public:
  explicit SubscriptionLogin(QObject *parent = nullptr,
                             QNetworkAccessManager *network = nullptr);
  void start(Subscription provider);
  Subscription provider() const { return Provider; }
  void cancel();
  QVariantMap state() const { return State; }
  QString browserUrl() const { return BrowserUrl; }
  QString bearer() const;
  QString credential() const;
  static QString unavailable();
signals:
  void changed();

private:
  void receive();
  void fail(const QString &message);
  void stop();
  Subscription Provider = Subscription::None;
  QNetworkAccessManager *Network;
  QNetworkReply *Reply = nullptr;
  QTimer Deadline, Poll;
  QString Device, BrowserUrl;
  QVariantMap State{{"status", "idle"}};
  QJsonObject Tokens;
};

/// Model and catalog requests share the same authorization boundary. A
/// cancelled consumer detaches without interrupting a rotating token write.
class ModelAuthorization final : public QObject {
public:
  using Result = QPair<QString, QString>; // API key, bearer or error; never a
                                          // refresh token
  using Callback = std::function<void(const QString &, const QString &)>;
  void resolve(const ModelProfile &profile, const QString &key, Callback done);
  bool pending() const { return Pending != nullptr; }
  bool cancel();

private:
  QFutureWatcher<Result> *Pending = nullptr;
};

/// Blocking keychain operations. Call on a credential I/O thread only.
ModelAuthorization::Result
subscriptionAccess(Subscription provider, const QString &directory,
                   const QString &id, QNetworkAccessManager *network = nullptr);
bool removeSubscriptionCredential(Subscription provider,
                                  const QString &directory, const QString &id,
                                  QNetworkAccessManager *network = nullptr);
} // namespace neverd::harness

#endif // NEVERD_TOOLS_HARNESS_MODELS_SUBSCRIPTIONAUTH_H
