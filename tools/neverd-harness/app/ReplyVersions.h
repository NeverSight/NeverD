//===- ReplyVersions.h - In-place answer versions ---------------*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// Persist a selected answer and the corresponding public model context.
//===----------------------------------------------------------------------===//

#ifndef NEVERD_TOOLS_HARNESS_APP_REPLYVERSIONS_H
#define NEVERD_TOOLS_HARNESS_APP_REPLYVERSIONS_H

#include <QJsonObject>
#include <QString>

namespace neverd::harness {
struct ModelProfile;
struct Project;

/// Replace a conversation and its public model context together. Pending
/// tool effects cannot be abandoned by switching an answer version.
bool saveReplyRevision(const Project &project, const QString &session,
                       const ModelProfile &profile,
                       const QJsonObject &conversation, QJsonObject &usage,
                       QString &notice, QString &error);
} // namespace neverd::harness

#endif // NEVERD_TOOLS_HARNESS_APP_REPLYVERSIONS_H
