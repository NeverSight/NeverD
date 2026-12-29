//===- Credentials.h - User-local model credentials -------------*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// Separate secret storage from exportable configuration and project data.
//===----------------------------------------------------------------------===//

#ifndef NEVERD_TOOLS_HARNESS_MODELS_CREDENTIALS_H
#define NEVERD_TOOLS_HARNESS_MODELS_CREDENTIALS_H

#include "Subscription.h"

#include <QString>

namespace neverd::harness {
class Credentials {
public:
  explicit Credentials(QString directory,
                       Subscription provider = Subscription::None);
  bool store(const QString &key, QString &id, QString &error) const;
  // A rotating refresh token must replace the record seen by all clients.
  bool replaceSubscription(const QString &id, const QString &record,
                           QString &error) const;
  bool read(const QString &id, QString &key, QString &error) const;
  bool remove(const QString &id) const;
  static bool validateKey(const QString &key, QString &error);

private:
  bool write(const QString &id, const QString &key, QString &error) const;
  QString account(const QString &id) const;
  QString path(const QString &id) const;
  QString Directory;
  Subscription Provider;
};
} // namespace neverd::harness

#endif // NEVERD_TOOLS_HARNESS_MODELS_CREDENTIALS_H
