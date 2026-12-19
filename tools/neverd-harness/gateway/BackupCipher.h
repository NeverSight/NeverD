//===- BackupCipher.h - Client snapshot encryption --------------*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// Authenticate complete v1 backup records without changing their IDs or
/// digests. The random key stays in the native user credential store.
//===----------------------------------------------------------------------===//

#ifndef NEVERD_TOOLS_HARNESS_GATEWAY_BACKUPCIPHER_H
#define NEVERD_TOOLS_HARNESS_GATEWAY_BACKUPCIPHER_H

#include <QByteArray>
#include <QString>
#include <optional>
#include <string>

namespace neverd::harness {
class BackupCipher {
public:
  BackupCipher() = default;
  BackupCipher(const BackupCipher &) = delete;
  BackupCipher &operator=(const BackupCipher &) = delete;
  ~BackupCipher();

  bool create(const QString &home);
  // The snapshot ID used in authenticated data stays fixed when a lost
  // native credential is re-enrolled under a fresh account.
  bool enroll(const QString &home);
  void discard(const QString &home);
  bool unlock(const QString &home, const QString &id, const QString &account);
  const QString &id() const { return Id; }
  const QString &account() const { return Account; }
  void swap(BackupCipher &other);
  bool writeRecoveryKey(const QString &path);
  bool readRecoveryKey(const QString &path);
  std::string wrap(const BackupCipher &other, const std::string &role) const;
  bool unwrap(const BackupCipher &wrapping, const QString &id,
              const std::string &role, const std::string &envelope);
  bool ready() const { return !Key.isEmpty(); }
  std::string seal(const std::string &plain, const std::string &label) const;
  std::optional<std::string> open(const std::string &envelope,
                                  const std::string &label) const;
  static bool encrypted(const std::string &record);

private:
  QString Id, Account;
  QByteArray Key;
};
} // namespace neverd::harness

#endif // NEVERD_TOOLS_HARNESS_GATEWAY_BACKUPCIPHER_H
