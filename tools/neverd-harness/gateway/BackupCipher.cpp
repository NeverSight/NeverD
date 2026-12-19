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
#include <QRandomGenerator>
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

bool BackupCipher::create(const QString &home) {
  auto secret = randomBytes<KeyBytes>();
  auto encoded = secret.toBase64();
  QString error;
#ifdef Q_OS_WIN
  const bool ok = Credentials(home + "/client-backups")
                      .store(QString::fromLatin1(encoded), Id, error);
#else
  Q_UNUSED(home)
  Id = QUuid::createUuid().toString(QUuid::WithoutBraces);
  const bool ok = keyring::store("backup:" + Id, encoded, error);
#endif
  crypto_wipe(encoded.data(), encoded.size());
  const bool verified = ok && unlock(home, Id) && secret == Key;
  crypto_wipe(secret.data(), secret.size());
  if (ok && !verified)
    discard(home);
  return verified;
}

void BackupCipher::discard(const QString &home) {
#ifdef Q_OS_WIN
  Credentials(home + "/client-backups").remove(Id);
#else
  Q_UNUSED(home)
  keyring::remove("backup:" + Id);
#endif
}

bool BackupCipher::unlock(const QString &home, const QString &id) {
  QString error;
  QByteArray encoded;
#ifdef Q_OS_WIN
  QString secret;
  if (!Credentials(home + "/client-backups").read(id, secret, error))
    return false;
  encoded = secret.toLatin1();
  secret.fill(QChar::Null);
#else
  Q_UNUSED(home)
  if (!keyring::read("backup:" + id, encoded, error))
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
