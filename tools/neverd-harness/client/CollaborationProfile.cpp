//===- CollaborationProfile.cpp - Explicit terminal connection ----------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//

#include "CollaborationProfile.h"

#include "Config.h"

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonDocument>
#include <QJsonObject>

namespace neverd::harness {
std::optional<CollaborationProfile>
CollaborationProfile::load(const QString &path) {
  QFile file(path);
  if (!QFileInfo(file).isFile() || !file.open(QIODevice::ReadOnly))
    return std::nullopt;
  const auto data = file.read(kCollabProfileBytes + 1);
  if (data.size() > kCollabProfileBytes || file.error() != QFile::NoError)
    return std::nullopt;
  auto fields = QJsonDocument::fromJson(data).object();
  const auto server = fields.take("server").toString();
  const auto token = fields.take("tokenFile").toString();
  const auto channel = fields.contains("channel")
                           ? fields.take("channel").toString()
                           : QStringLiteral("general");
  if (server.isEmpty() || token.isEmpty() || channel.isEmpty() ||
      token.contains(QChar::Null) || fields["peer"].toString().isEmpty())
    return std::nullopt;
  // Do not forward arbitrary action, grant or authentication fields. A
  // misspelled cap must not turn into an unlimited grant.
  for (auto it = fields.constBegin(); it != fields.constEnd(); ++it)
    if (it.key() != "peer" && it.key() != "maxRounds" &&
        it.key() != "budgetUsd" && it.key() != "rateUsd" &&
        it.key() != "structured" && it.key() != "waitForPeer")
      return std::nullopt;
  // Validate the shape before handing values to the editable terminal
  // form. In particular, null/empty prices cannot mean "opt out".
  if (fields.contains("budgetUsd") || fields.contains("rateUsd")) {
    if (fields.value("budgetUsd").toString().trimmed().isEmpty() ||
        fields.value("rateUsd").toString().trimmed().isEmpty())
      return std::nullopt;
  }
  if (fields.contains("maxRounds")) {
    const auto rounds = fields.value("maxRounds").toInt();
    if (rounds < 1 || rounds > kCollabMaxRounds)
      return std::nullopt;
  }
  for (const auto *flag : {"structured", "waitForPeer"})
    if (fields.contains(flag) && !fields.value(flag).isBool())
      return std::nullopt;
  if (!fields.contains("waitForPeer"))
    fields["waitForPeer"] = true;
  return CollaborationProfile{
      {{"server", server},
       {"channel", channel},
       {"tokenFile", QFileInfo(file).absoluteDir().absoluteFilePath(token)}},
      fields.toVariantMap()};
}

QVariantMap CollaborationProfile::connection(const QVariantMap &channel) {
  QFile file(channel.value("tokenFile").toString());
  if (!QFileInfo(file).isFile() || !file.open(QIODevice::ReadOnly))
    return {};
  const auto data = file.read(kCollabTokenCharacters + 3);
  if (!file.atEnd() || file.error() != QFile::NoError ||
      data.trimmed().size() != kCollabTokenCharacters)
    return {};
  return {{"action", "connect"},
          {"server", channel.value("server")},
          {"channel", channel.value("channel")},
          {"token", QString::fromLatin1(data.trimmed())}};
}
} // namespace neverd::harness
