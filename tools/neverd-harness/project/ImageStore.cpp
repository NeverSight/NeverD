//===- ImageStore.cpp - Project-local conversation images -----------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// Content-addressed PNGs, verified again at the provider boundary.
//===----------------------------------------------------------------------===//

#include "ImageStore.h"

#include "Config.h"
#include "ProjectStore.h"
#include "models/ModelProfile.h"

#include <QCoreApplication>
#include <QCryptographicHash>
#include <QDir>
#include <QFile>
#include <QRegularExpression>
#include <QSaveFile>
#include <QSet>
#include <QtEndian>

namespace neverd::harness::images {
namespace {
QString digest(const QByteArray &bytes) {
  return QString::fromLatin1(
      QCryptographicHash::hash(bytes, QCryptographicHash::Sha256).toHex());
}

QString imagePath(const QString &directory, const QString &hash, bool create) {
  if (directory.isEmpty() || !ProjectStore::validHash(hash))
    return {};
  QDir dir(directory);
  for (const auto &part :
       {QFileInfo(ProjectStore::stateDirectory(directory)).fileName(),
        QStringLiteral("attachments"), QStringLiteral("images")}) {
    const QFileInfo item(dir.filePath(part));
    if (item.isSymLink() || item.isJunction() ||
        (!item.isDir() && (!create || !dir.mkdir(part))) || !dir.cd(part))
      return {};
  }
  const QFileInfo file(dir.filePath(hash + ".png"));
  if (file.isSymLink() || file.isJunction() ||
      (file.exists() && !file.isFile()))
    return {};
  return file.absoluteFilePath();
}

} // namespace

QByteArray read(const QString &directory, const QJsonObject &ref,
                QString &error) {
  if (valid(ref)) {
    const auto hash = ref["sha256"].toString();
    QFile file(imagePath(directory, hash, false));
    if (!file.fileName().isEmpty() && file.open(QIODevice::ReadOnly) &&
        file.size() == ref["bytes"].toInteger()) {
      auto data = file.read(kImageStoredBytes + 1);
      if (data.size() == file.size() && data.size() >= 45 &&
          qFromBigEndian<quint32>(data.constData() + 16) ==
              quint32(ref["width"].toInt()) &&
          qFromBigEndian<quint32>(data.constData() + 20) ==
              quint32(ref["height"].toInt()) &&
          digest(data) == hash)
        return data;
    }
  }
  error = QCoreApplication::translate(
      "ImageAttachments", "An attached image is missing or changed. Remove it "
                          "and attach it again.");
  return {};
}

namespace {
QString unsupported() {
  return QCoreApplication::translate(
      "ImageAttachments", "This model does not accept images. Choose a vision "
                          "model or remove the images.");
}
} // namespace

QJsonArray references(const QJsonArray &context) {
  QJsonArray result;
  for (const auto &value : context)
    if (value.toObject()["kind"] == "image")
      result.append(value);
  return result;
}

bool valid(const QJsonObject &ref) {
  const auto w = ref["width"].toInt(), h = ref["height"].toInt();
  const auto n = ref["bytes"].toInteger();
  return ref["kind"] == "image" && ref["mimeType"] == "image/png" &&
         ref["title"].isString() && ref["text"] == "" &&
         ProjectStore::validHash(ref["sha256"]) && w > 0 &&
         w <= kImageMaxSide && h > 0 && h <= kImageMaxSide && n > 0 &&
         n <= kImageStoredBytes;
}

QJsonObject store(const Project &project, const QString &base64,
                  const QString &title, QString &error) {
  if (base64.size() > ((kImageStoredBytes + 2) / 3) * 4) {
    error = QCoreApplication::translate("ImageAttachments",
                                        "The image is too large.");
    return {};
  }
  const auto data = QByteArray::fromBase64(
      base64.toLatin1(), QByteArray::AbortOnBase64DecodingErrors);
  if (data.size() < 45 || data.size() > kImageStoredBytes ||
      !data.startsWith(
          QByteArray::fromHex("89504e470d0a1a0a0000000d49484452")) ||
      !data.endsWith(QByteArray::fromHex("0000000049454e44ae426082"))) {
    error =
        QCoreApplication::translate("ImageAttachments", "Invalid PNG image.");
    return {};
  }
  const auto hash = digest(data);
  const QJsonObject ref{
      {"kind", "image"},
      {"title", QFileInfo(title).fileName()},
      {"text", ""},
      {"mimeType", "image/png"},
      {"sha256", hash},
      {"width", int(qFromBigEndian<quint32>(data.constData() + 16))},
      {"height", int(qFromBigEndian<quint32>(data.constData() + 20))},
      {"bytes", data.size()}};
  if (!valid(ref)) {
    error = QCoreApplication::translate("ImageAttachments",
                                        "Invalid image dimensions.");
    return {};
  }
  const auto path = imagePath(project.Directory, hash, true);
  if (!path.isEmpty() && QFileInfo::exists(path)) {
    if (!read(project.Directory, ref, error).isEmpty())
      return ref;
    return {};
  }
  QSaveFile file(path);
  if (path.isEmpty() || !file.open(QIODevice::WriteOnly) ||
      file.write(data) != data.size() || !file.commit()) {
    error = QCoreApplication::translate(
        "ImageAttachments", "Could not save the image in this project.");
    return {};
  }
  return ref;
}

bool ready(const Project &project, const ModelProfile &profile,
           const QJsonArray &context, QString &error) {
  const auto images = references(context);
  if (images.isEmpty())
    return true;
  if (!profile.allowsImages()) {
    error = unsupported();
    return false;
  }
  if (images.size() > kImagesPerInput) {
    error = QCoreApplication::translate("ImageAttachments",
                                        "Attach up to %1 images per message.")
                .arg(kImagesPerInput);
    return false;
  }
  for (const auto &image : images)
    if (read(project.Directory, image.toObject(), error).isEmpty())
      return false;
  return true;
}

bool restoreFailedInput(QJsonObject &conversation, const QString &replyId) {
  // A rejected send may finish after the person started another draft.
  // Keep the original user message and never overwrite a newer edit.
  const auto messages = conversation["messages"].toArray();
  if (messages.size() < 2 || messages.last().toObject()["id"] != replyId ||
      !conversation["draft"].toString().isEmpty() ||
      !conversation["context"].toArray().isEmpty() ||
      !conversation["pendingInputs"].toArray().isEmpty())
    return false;
  const auto input = messages.at(messages.size() - 2).toObject();
  if (input["role"] != "user" || input["status"] != "saved" ||
      conversation.value("replyVersions")
          .toObject()
          .contains(input["id"].toString()) ||
      references(input["context"].toArray()).isEmpty())
    return false;
  conversation["draft"] = input["text"];
  conversation["context"] = input["context"];
  return true;
}

void collectUnused(const Project &project) {
  // Run only after the removal has been committed. Include archived sessions,
  // side chats, deferred inputs, draft imageSlots and immutable transcript
  // segments. If any owner cannot be read, retain the files for a later
  // cleanup.
  const QDir state(ProjectStore::stateDirectory(project));
  const auto unsafe = [](const QFileInfo &info) {
    return info.isSymLink() || info.isJunction() ||
           (info.exists() && (!info.isDir() || !info.isReadable()));
  };
  QDir images(state.filePath("attachments/images"));
  if (unsafe(QFileInfo(state.path())) ||
      unsafe(QFileInfo(state.filePath("attachments"))) ||
      unsafe(QFileInfo(images.path())) || !images.exists())
    return;
  QSet<QString> candidates;
  for (const auto &name :
       images.entryList({"*.png"}, QDir::Files | QDir::NoSymLinks)) {
    const auto hash = name.chopped(4);
    if (ProjectStore::validHash(hash))
      candidates.insert(hash);
  }
  if (candidates.isEmpty())
    return;
  const QDir sessions(state.filePath("sessions"));
  if (unsafe(QFileInfo(sessions.path())))
    return;
  QStringList roots{state.path()};
  for (const auto &entry : sessions.entryInfoList(
           QDir::Dirs | QDir::NoDotAndDotDot | QDir::Hidden)) {
    if (unsafe(entry))
      return;
    roots.append(entry.absoluteFilePath());
  }
  static const QRegularExpression hashPattern("[0-9a-f]{64}");
  for (const auto &root : roots) {
    const QDir router(QDir(root).filePath("router"));
    if (unsafe(QFileInfo(router.path())))
      return;
    for (const auto &file : router.entryInfoList(
             {"conversation*.json", "context.json*", "subagent-*.json"},
             QDir::Files | QDir::Hidden | QDir::System)) {
      if (!file.isFile() || file.isSymLink() || file.isJunction() ||
          file.size() > kMaxStateBytes)
        return;
      QFile input(file.filePath());
      if (!input.open(QIODevice::ReadOnly))
        return;
      const auto bytes = input.read(kMaxStateBytes + 1);
      if (bytes.size() != file.size())
        return;
      const auto text = QString::fromUtf8(bytes);
      auto matches = hashPattern.globalMatch(text);
      while (matches.hasNext())
        candidates.remove(matches.next().captured());
      if (candidates.isEmpty())
        return;
    }
  }
  for (const auto &hash : candidates) {
    const auto path = imagePath(project.Directory, hash, false);
    QFile file(path);
    if (path.isEmpty() || !file.open(QIODevice::ReadOnly) ||
        file.size() > kImageStoredBytes ||
        digest(file.read(kImageStoredBytes + 1)) != hash)
      continue;
    file.close();
    QFile::remove(path);
  }
}

// Retain complete recent image turns in order. A current attachment always
// takes priority. The saved turn still owns its references after compaction.
void limitReplay(QJsonArray &history, const QJsonArray &current,
                 const ModelProfile &profile) {
  auto remaining = kImagesPerRequestBytes;
  auto imageSlots = kImagesPerInput;
  const auto charge = [&](const QJsonArray &refs) {
    for (const auto &ref : refs) {
      --imageSlots;
      remaining -= ref.toObject()["bytes"].toInteger();
    }
  };
  for (const auto &item : current)
    charge(item.toObject()["ndImages"].toArray());
  for (auto i = history.size(); i-- > 0;) {
    auto message = history.at(i).toObject();
    if (!message.contains("ndImages"))
      continue;
    charge(message["ndImages"].toArray());
    if (imageSlots < 0 || remaining < 0 || !profile.allowsImages()) {
      message.remove("ndImages");
      message["content"] = message["content"].toString() +
                           "\n[Earlier images are not included in this "
                           "request. Ask for a reattachment if needed.]";
      history[i] = message;
    }
  }
}

qint64 estimate(const QJsonObject &request) {
  qint64 extra = 0;
  const auto items =
      request[request.contains("messages") ? "messages" : "input"].toArray();
  for (const auto &item : items) {
    const auto images = item.toObject()["ndImages"].toArray();
    for (const auto &image : images) {
      const auto ref = image.toObject();
      if (valid(ref))
        // Approximate vision units from 32-pixel patches. Measured provider
        // input tokens replace the estimate when a response arrives.
        extra += ((ref["width"].toInt() + 31) / 32) *
                 ((ref["height"].toInt() + 31) / 32);
    }
  }
  return extra;
}

bool materialize(const QString &directory, const ModelProfile &profile,
                 QJsonObject &request, QString &error) {
  const bool responses = profile.Protocol == ModelProtocol::Responses;
  const QString key = responses ? "input" : "messages";
  auto items = request[key].toArray();
  qint64 remaining = kImagesPerRequestBytes;
  bool changed = false;
  for (auto i = items.size(); i-- > 0;) {
    auto message = items[i].toObject();
    if (!message.contains("ndImages"))
      continue;
    const auto refs = message.take("ndImages").toArray();
    if (message["role"] != "user" || !message["content"].isString() ||
        refs.isEmpty() || refs.size() > kImagesPerInput) {
      error = QCoreApplication::translate("ImageAttachments",
                                          "Invalid saved image references.");
      return false;
    }
    if (!profile.allowsImages()) {
      error = unsupported();
      return false;
    }
    QJsonArray blocks;
    if (!message["content"].toString().isEmpty())
      blocks.append(QJsonObject{{"type", responses ? "input_text" : "text"},
                                {"text", message["content"]}});
    for (const auto &value : refs) {
      const auto ref = value.toObject();
      const auto bytes = read(directory, ref, error);
      if (bytes.isEmpty())
        return false;
      remaining -= bytes.size();
      if (remaining < 0) {
        error = QCoreApplication::translate(
            "ImageAttachments", "Too many images in the active context. "
                                "Compact it or start a new conversation.");
        return false;
      }
      const auto data = QString::fromLatin1(bytes.toBase64());
      if (profile.Protocol == ModelProtocol::Messages) {
        blocks.append(
            QJsonObject{{"type", "image"},
                        {"source", QJsonObject{{"type", "base64"},
                                               {"media_type", "image/png"},
                                               {"data", data}}}});
      } else {
        const auto url = "data:image/png;base64," + data;
        blocks.append(
            responses ? QJsonObject{{"type", "input_image"}, {"image_url", url}}
                      : QJsonObject{{"type", "image_url"},
                                    {"image_url", QJsonObject{{"url", url}}}});
      }
    }
    message["content"] = blocks;
    items[i] = message;
    changed = true;
  }
  if (changed)
    request[key] = items;
  return true;
}
} // namespace neverd::harness::images
