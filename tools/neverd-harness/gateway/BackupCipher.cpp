//===- BackupCipher.cpp - Authenticated client backup envelopes -----------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// XChaCha20-Poly1305 with a fresh random nonce for every sealed record.
//===----------------------------------------------------------------------===//

#include "BackupCipher.h"

#ifdef Q_OS_WIN
#include "models/Credentials.h"
#else
#include "platform/Keyring.h"
#endif
#include <QFile>
#include <QRandomGenerator>
#include <QTemporaryFile>
#include <QUuid>
#include <array>
#include <cstdint>
#include <monocypher.h>
#include <string_view>

namespace neverd::harness {
namespace {
constexpr std::string_view Prefix = "NDB2:";
constexpr int KeyBytes = 32, NonceBytes = 24, TagBytes = 16;

template <int Size> QByteArray randomBytes() {
  std::array<quint32, Size / sizeof(quint32)> words;
  QRandomGenerator::system()->fillRange(words.data(), words.size());
  QByteArray bytes(reinterpret_cast<const char *>(words.data()), Size);
  crypto_wipe(words.data(), sizeof(words));
  return bytes;
}

const uint8_t *bytes(const QByteArray &data) {
  return reinterpret_cast<const uint8_t *>(data.constData());
}

QByteArray context(const QString &id, const std::string &label) {
  return "NDB2:" + id.toUtf8() + ":" + QByteArray::fromStdString(label);
}
} // namespace

BackupCipher::~BackupCipher() { crypto_wipe(Key.data(), Key.size()); }

void BackupCipher::swap(BackupCipher &other) {
  Id.swap(other.Id);
  Account.swap(other.Account);
  Key.swap(other.Key);
}

bool BackupCipher::create(const QString &home) {
  Key = randomBytes<KeyBytes>();
  if (!enroll(home))
    return false;
  Id = Account;
  return true;
}

bool BackupCipher::enroll(const QString &home) {
  auto encoded = Key.toBase64();
  QString error;
#ifdef Q_OS_WIN
  const bool ok = Credentials(home + "/client-backups")
                      .store(QString::fromLatin1(encoded), Account, error);
#else
  Q_UNUSED(home)
  Account = QUuid::createUuid().toString(QUuid::WithoutBraces);
  const bool ok = keyring::store("backup:" + Account, encoded, error);
#endif
  crypto_wipe(encoded.data(), encoded.size());
  BackupCipher stored;
  const bool verified = ok && stored.unlock(home, Account, Account) &&
                        crypto_verify32(bytes(Key), bytes(stored.Key)) == 0;
  if (ok && !verified)
    discard(home);
  return verified;
}

void BackupCipher::discard(const QString &home) {
  if (Account.isEmpty())
    return;
#ifdef Q_OS_WIN
  Credentials(home + "/client-backups").remove(Account);
#else
  Q_UNUSED(home)
  keyring::remove("backup:" + Account);
#endif
}

bool BackupCipher::unlock(const QString &home, const QString &id,
                          const QString &account) {
  QString error;
  QByteArray encoded;
#ifdef Q_OS_WIN
  QString secret;
  if (!Credentials(home + "/client-backups").read(account, secret, error))
    return false;
  encoded = secret.toLatin1();
  secret.fill(QChar::Null);
#else
  Q_UNUSED(home)
  if (!keyring::read("backup:" + account, encoded, error))
    return false;
#endif
  Key =
      QByteArray::fromBase64(encoded, QByteArray::AbortOnBase64DecodingErrors);
  crypto_wipe(encoded.data(), encoded.size());
  if (Key.size() != KeyBytes) {
    Key.clear();
    return false;
  }
  Id = id;
  Account = account;
  return true;
}

// A separate random key, not an export of the native account. Only filenames
// cross the workspace protocol. Publish a complete owner-only file, never
// replace a user's existing key (or any other file).
bool BackupCipher::writeRecoveryKey(const QString &path) {
  QTemporaryFile file(path + ".XXXXXX");
  if (!file.open() ||
      !file.setPermissions(QFile::ReadOwner | QFile::WriteOwner))
    return false;
  Id = QUuid::createUuid().toString(QUuid::WithoutBraces);
  Key = randomBytes<KeyBytes>();
  auto data = "NDK1:" + Id.toLatin1() + ":" + Key.toBase64();
  const bool written = file.write(data) == data.size() && file.flush();
  crypto_wipe(data.data(), data.size());
  file.close();
  if (!written || !file.rename(path))
    return false;
  file.setAutoRemove(false);
  BackupCipher saved;
  return saved.readRecoveryKey(path) && saved.id() == Id &&
         crypto_verify32(bytes(Key), bytes(saved.Key)) == 0;
}

bool BackupCipher::readRecoveryKey(const QString &path) {
  QFile file(path);
  // NDK1: + canonical UUID + : + Base64 of 32 bytes.
  constexpr int encodedSize = 4 * ((KeyBytes + 2) / 3);
  constexpr int offset = 5 + 36 + 1;
  if (!file.open(QIODevice::ReadOnly) || file.size() != offset + encodedSize)
    return false;
  auto data = file.read(offset + encodedSize);
  if (data.size() != offset + encodedSize || !data.startsWith("NDK1:") ||
      data[offset - 1] != ':')
    return false;
  Id = QString::fromLatin1(data.constData() + 5, 36);
  Key = QByteArray::fromBase64(
      QByteArray::fromRawData(data.constData() + offset, encodedSize),
      QByteArray::AbortOnBase64DecodingErrors);
  crypto_wipe(data.data(), data.size());
  return Key.size() == KeyBytes && !QUuid(Id).isNull() &&
         QUuid(Id).toString(QUuid::WithoutBraces) == Id;
}

std::string BackupCipher::wrap(const BackupCipher &other,
                               const std::string &role) const {
  auto raw = other.Key.toStdString();
  auto result = seal(raw, role + ":" + other.Id.toStdString());
  crypto_wipe(raw.data(), raw.size());
  return result;
}

bool BackupCipher::unwrap(const BackupCipher &wrapping, const QString &id,
                          const std::string &role,
                          const std::string &envelope) {
  auto raw = wrapping.open(envelope, role + ":" + id.toStdString());
  if (!raw || raw->size() != KeyBytes)
    return false;
  Key = QByteArray::fromStdString(*raw);
  crypto_wipe(raw->data(), raw->size());
  Id = id;
  return true;
}

bool BackupCipher::encrypted(const std::string &record) {
  return record.starts_with(Prefix);
}

std::string BackupCipher::seal(const std::string &plain,
                               const std::string &label) const {
  Q_ASSERT(ready());
  const auto aad = context(Id, label);
  auto payload = randomBytes<NonceBytes>();
  payload.resize(NonceBytes + TagBytes + plain.size());
  auto *p = reinterpret_cast<uint8_t *>(payload.data());
  crypto_aead_lock(p + NonceBytes + TagBytes, p + NonceBytes, bytes(Key), p,
                   bytes(aad), aad.size(),
                   reinterpret_cast<const uint8_t *>(plain.data()),
                   plain.size());
  return std::string(Prefix) + payload.toBase64().toStdString();
}

std::optional<std::string> BackupCipher::open(const std::string &envelope,
                                              const std::string &label) const {
  if (!ready() || !encrypted(envelope))
    return std::nullopt;
  const auto payload = QByteArray::fromBase64(
      QByteArray::fromStdString(envelope.substr(Prefix.size())),
      QByteArray::AbortOnBase64DecodingErrors);
  if (payload.size() < NonceBytes + TagBytes)
    return std::nullopt;
  const auto aad = context(Id, label);
  const auto *p = bytes(payload);
  std::string plain(payload.size() - NonceBytes - TagBytes, '\0');
  if (crypto_aead_unlock(reinterpret_cast<uint8_t *>(plain.data()),
                         p + NonceBytes, bytes(Key), p, bytes(aad), aad.size(),
                         p + NonceBytes + TagBytes, plain.size()) != 0)
    return std::nullopt;
  return plain;
}
} // namespace neverd::harness
