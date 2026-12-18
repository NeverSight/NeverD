//===- ClientListing.cpp - Live gateway discovery -------------------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//

#include "ClientListing.h"

#include <QCoreApplication>
#include <QCryptographicHash>
#include <QDir>
#include <QJsonDocument>

namespace neverd::harness {
namespace {
// Use the complete frozen catalog (including schemas and source types).
// No client identity, tool names, arguments or credentials go into the lock.
QString prefix(const QByteArray &registration, const QJsonArray &tools) {
  QCryptographicHash hash(QCryptographicHash::Sha256);
  hash.addData(registration);
  hash.addData(QJsonDocument(tools).toJson(QJsonDocument::Compact));
  return ".gateway-" + QString::fromLatin1(hash.result().toHex()) + "-";
}
} // namespace

std::unique_ptr<QLockFile> holdListing(const QString &home,
                                       const QByteArray &registration,
                                       const QJsonArray &tools) {
  // Several windows can have the same registration open simultaneously.
  const auto file = prefix(registration, tools) +
                    QString::number(QCoreApplication::applicationPid()) +
                    ".lock";
  auto lock = std::make_unique<QLockFile>(QDir(home).filePath(file));
  if (!lock->tryLock())
    return {};
  return lock;
}

bool hasListing(const QString &home, const QByteArray &registration,
                const QJsonArray &tools) {
  if (registration.isEmpty())
    return false;
  const QDir directory(home);
  const auto files =
      directory.entryList({prefix(registration, tools) + "*.lock"},
                          QDir::Files | QDir::Hidden | QDir::NoSymLinks);
  for (const auto &file : files) {
    QLockFile lock(directory.filePath(file));
    // An editor may stay open for days. Check the owner, not the file age.
    // An abandoned lock can be acquired and is removed on destruction.
    lock.setStaleLockTime(0);
    qint64 pid;
    if (!lock.tryLock() && lock.error() == QLockFile::LockFailedError &&
        lock.getLockInfo(&pid, nullptr, nullptr) &&
        file.endsWith("-" + QString::number(pid) + ".lock"))
      return true;
  }
  return false;
}
} // namespace neverd::harness
