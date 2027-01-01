//===- ImageStore.h - Project-local conversation images ---------*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// Image references travel with captured input. Only the outgoing HTTP
/// request needs the bytes, never the transcript or model audit record.
//===----------------------------------------------------------------------===//

#pragma once

#include <QJsonArray>
#include <QJsonObject>

namespace neverd::harness {
struct ModelProfile;
struct Project;

namespace images {
QJsonArray references(const QJsonArray &context);
QByteArray read(const QString &directory, const QJsonObject &ref,
                QString &error);
bool valid(const QJsonObject &ref);
void limitReplay(QJsonArray &history, const QJsonArray &current,
                 const ModelProfile &profile);
void collectUnused(const Project &project);
bool restoreFailedInput(QJsonObject &conversation, const QString &replyId);
QJsonObject store(const Project &project, const QString &base64,
                  const QString &title, QString &error);
bool ready(const Project &project, const ModelProfile &profile,
           const QJsonArray &context, QString &error);
qint64 estimate(const QJsonObject &request);
bool materialize(const QString &directory, const ModelProfile &profile,
                 QJsonObject &request, QString &error);
} // namespace images
} // namespace neverd::harness
