//===- EvidenceStore.cpp - Durable object-bound evidence ------------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
#include "EvidenceStore.h"

#include "Config.h"
#include "ImageStore.h"

#include <QBuffer>
#include <QCoreApplication>
#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonDocument>
#include <QSaveFile>
#include <QStringDecoder>
#include <QUuid>

namespace neverd::harness {
namespace {
struct Text {
  Q_DECLARE_TR_FUNCTIONS(neverd::harness::EvidenceStore)
};

bool identity(const QString &id) {
  return !QUuid(id).isNull() && QUuid(id).toString(QUuid::WithoutBraces) == id;
}
QString directory(const Project &project, const QString &id) {
  return QDir(ProjectStore::stateDirectory(project)).filePath("evidence/" + id);
}

bool readPage(QIODevice &source, qint64 offset, QJsonObject &evidence,
              QString &error) {
  if (offset > source.size() || !source.seek(offset)) {
    error = Text::tr("Cannot read the requested evidence page.");
    return false;
  }
  auto bytes = source.read(kMaxPreviewBytes);
  if (!source.atEnd()) {
    // Extend only to the end of a UTF-8 code point; page offsets are bytes.
    for (int i = 0; i < 3 && source.peek(1).size() &&
                    (quint8(source.peek(1)[0]) & 0xc0) == 0x80;
         ++i)
      bytes += source.read(1);
  }
  // save() writes literal UTF-8, without a signature. A U+FEFF at a page
  // boundary belongs to the text. There is no later chunk for this decoder.
  QStringDecoder decoder(QStringDecoder::Utf8,
                         QStringDecoder::Flag::ConvertInitialBom |
                             QStringDecoder::Flag::Stateless);
  const QString text = decoder(bytes);
  if (decoder.hasError()) {
    error = Text::tr("Invalid UTF-8 evidence content.");
    return false;
  }
  evidence["text"] = text;
  evidence["offset"] = offset;
  evidence["nextOffset"] = source.atEnd() ? qint64(-1) : source.pos();
  return true;
}
} // namespace
QString EvidenceStore::resultText(const QJsonObject &result) {
  QStringList pieces;
  for (const auto &entry : result["content"].toArray()) {
    const auto item = entry.toObject();
    if (item["type"] == "text")
      pieces.append(item["text"].toString());
  }
  for (const auto &entry : result["contents"].toArray())
    pieces.append(entry.toObject()["text"].toString());
  return pieces.join('\n');
}
QJsonObject EvidenceStore::resultMetadata(const QJsonObject &result) {
  if (result["structuredContent"].isObject())
    return result["structuredContent"].toObject();
  const auto text = resultText(result);
  const auto header = text.section('\n', 0, 0).toUtf8();
  return QJsonDocument::fromJson(header).object();
}
QJsonObject EvidenceStore::descriptor(const Project &project,
                                      const AnalysisObject &object,
                                      const QString &runId, const QString &tool,
                                      const QJsonObject &arguments,
                                      const QJsonObject &result) {
  const auto metadata = resultMetadata(result);
  return {
      {"version", 1},
      {"id", QUuid::createUuid().toString(QUuid::WithoutBraces)},
      {"projectId", project.Id},
      {"objectId", object.Id},
      {"objectName", object.Name},
      {"sha256", object.Sha256},
      {"runId", runId},
      {"tool", tool},
      {"arguments", arguments},
      {"address", arguments["address"].toString()},
      {"revision", metadata["revision"].toString()},
      {"createdAt",
       QDateTime::currentDateTimeUtc().toString(Qt::ISODateWithMs)},
      {"result", result},
      {"complete", true},
      {"issue", ""},
      {"successful", !result.contains("error") && !result["isError"].toBool()}};
}
bool EvidenceStore::save(const Project &project, QJsonObject evidence,
                         const QString &text, QString &error) {
  const auto root = directory(project, evidence["id"].toString());
  if (!QDir().mkpath(root)) {
    error = Text::tr("Cannot create the evidence directory.");
    return false;
  }
  QSaveFile content(QDir(root).filePath("content.txt"));
  const auto bytes = text.toUtf8();
  if (!content.open(QIODevice::WriteOnly) ||
      content.write(bytes) != bytes.size() || !content.commit()) {
    error = content.errorString();
    return false;
  }
  evidence["bytes"] = bytes.size();
  return ProjectStore::writeJson(QDir(root).filePath("evidence.json"), evidence,
                                 error);
}
QString EvidenceStore::idFromReference(const QString &reference) {
  const auto prefix = QStringLiteral("nd-evidence://");
  return reference.startsWith(prefix) ? reference.mid(prefix.size())
                                      : reference;
}
bool EvidenceStore::read(const Project &project, const QString &referenceText,
                         QJsonObject &evidence, QString &error, qint64 offset,
                         View view) {
  const auto id = idFromReference(referenceText);
  if (!identity(id) || offset < 0) {
    error = Text::tr("Invalid evidence identity or page.");
    return false;
  }
  const auto root = directory(project, id);
  const auto descriptor = QDir(root).filePath("evidence.json");
  // This answer goes to the model. It names the ID that was asked for and
  // never where the project lives on this machine: an ID a model mistyped
  // used to come back with the full path of the file that did not exist.
  if (!QFileInfo::exists(descriptor)) {
    error = Text::tr("No evidence has the ID %1.").arg(id);
    return false;
  }
  if (!ProjectStore::readJson(descriptor, evidence, error)) {
    error = Text::tr("Saved evidence %1 cannot be read.").arg(id);
    return false;
  }
  if (evidence["version"].toInt() != 1 || evidence["id"] != id ||
      evidence["projectId"] != project.Id || !evidence["complete"].isBool() ||
      !evidence["arguments"].isObject() || !evidence["tool"].isString() ||
      !evidence["revision"].isString() || !evidence["issue"].isString() ||
      !validateReference(reference(evidence), error)) {
    if (error.isEmpty())
      error = Text::tr("Invalid saved evidence.");
    return false;
  }
  bool objectMatches = false;
  for (const auto &object : project.Objects)
    if (object.Id == evidence["objectId"] &&
        object.Sha256 == evidence["sha256"])
      objectMatches = true;
  if (!objectMatches) {
    error =
        Text::tr("Evidence belongs to a different analysis object/version.");
    return false;
  }
  if (view == View::Descriptor)
    return true;
  QFile file(QDir(root).filePath("content.txt"));
  if (!file.open(QIODevice::ReadOnly)) {
    error = Text::tr("Cannot read the requested evidence page.");
    return false;
  }
  // Keep a readable historical page, but never treat a truncated or
  // extended file as the complete snapshot described by the record.
  if (evidence["bytes"].toInteger(-1) != file.size()) {
    evidence["complete"] = false;
    evidence["issue"] =
        Text::tr("The saved text length does not match the evidence record. "
                 "This text is for reference only.");
  }
  // A single minified line can exceed a display page. Decode its JSON
  // envelope before paging; byte offsets in an escaped string are not
  // positions in source. Leave the snapshot used by the model intact.
  if (view == View::Reader && evidence["tool"] == "read_script_code" &&
      evidence["arguments"].toObject()["format"] == "json" &&
      evidence["complete"].toBool() && evidence["successful"].toBool() &&
      file.size() > kMaxPreviewBytes) {
    const auto size = evidence["bytes"].toInteger();
    if (size > kMaxStateBytes) {
      error = Text::tr("Cannot read the requested evidence page.");
      return false;
    }
    const auto stored = file.read(size);
    auto header = QJsonDocument::fromJson(stored).object();
    const auto body = header.take("text");
    if (stored.size() != size || !body.isString()) {
      error = Text::tr("Invalid saved evidence.");
      return false;
    }
    QBuffer document;
    document.setData(QJsonDocument(header).toJson(QJsonDocument::Compact) +
                     '\n' + body.toString().toUtf8());
    document.open(QIODevice::ReadOnly);
    return readPage(document, offset, evidence, error);
  }
  return readPage(file, offset, evidence, error);
}
QJsonObject EvidenceStore::reference(const QJsonObject &evidence) {
  return {{"kind", "evidence"},
          {"title", evidence["objectName"].toString() + " · " +
                        evidence["tool"].toString()},
          {"objectId", evidence["objectId"]},
          {"sha256", evidence["sha256"]},
          {"evidenceId", evidence["id"]},
          {"address", evidence["address"]},
          {"revision", evidence["revision"]},
          {"text", evidence["text"].toString()}};
}
bool EvidenceStore::validateReference(const QJsonObject &value,
                                      QString &error) {
  const auto kind = value["kind"].toString();
  if (kind == "image") {
    if (images::valid(value))
      return true;
    error = Text::tr("Invalid attached image.");
    return false;
  }
  if (!QStringList{"object", "address", "selection", "file", "evidence"}
           .contains(kind) ||
      !value["title"].isString() || !value["text"].isString()) {
    error = Text::tr("Invalid attached context reference.");
    return false;
  }
  if (value.contains("passage")) {
    const auto passage = value["passage"].toObject();
    if (kind != "selection" || !identity(passage["messageId"].toString()) ||
        passage["start"].toInt(-1) < 0 ||
        (passage.contains("version") &&
         (passage["version"].toInt() <= 0 || !passage["prefix"].isString() ||
          !passage["suffix"].isString() ||
          passage["prefix"].toString().size() > kPassageContextCharacters ||
          passage["suffix"].toString().size() > kPassageContextCharacters))) {
      error = Text::tr("Invalid conversation passage.");
      return false;
    }
  }
  if (kind != "file" && kind != "selection") {
    if (!identity(value["objectId"].toString()) ||
        !ProjectStore::validHash(value["sha256"])) {
      error = Text::tr("Context reference has no valid object identity.");
      return false;
    }
  }
  if (kind == "evidence" && !identity(value["evidenceId"].toString())) {
    error = Text::tr("Invalid evidence reference.");
    return false;
  }
  return true;
}
bool EvidenceStore::validateBindings(const Project &project,
                                     const QJsonArray &references,
                                     QString &error) {
  for (const auto &entry : references) {
    const auto value = entry.toObject();
    if (!validateReference(value, error))
      return false;
    if (!value.contains("objectId"))
      continue;
    bool matched = false;
    for (const auto &object : project.Objects)
      if (object.Id == value["objectId"] && object.Sha256 == value["sha256"])
        matched = true;
    if (!matched) {
      error = Text::tr("A captured context reference belongs to a changed or "
                       "removed analysis object.");
      return false;
    }
  }
  return true;
}
} // namespace neverd::harness
