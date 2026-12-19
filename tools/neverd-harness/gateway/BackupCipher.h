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
  void discard(const QString &home);
  bool unlock(const QString &home, const QString &id);
  const QString &id() const { return Id; }
  bool ready() const { return !Key.isEmpty(); }
  std::string seal(const std::string &plain, const std::string &label) const;
  std::optional<std::string> open(const std::string &envelope,
                                  const std::string &label) const;
  static bool encrypted(const std::string &record);

private:
  QString Id;
  QByteArray Key;
};
} // namespace neverd::harness

#endif // NEVERD_TOOLS_HARNESS_GATEWAY_BACKUPCIPHER_H
