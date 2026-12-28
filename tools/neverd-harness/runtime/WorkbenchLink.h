//===- WorkbenchLink.h - Workbench desktop transport -----------*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//

/// \file
/// Shared workbench discovery, verified evidence links and request delivery.

#ifndef NEVERD_TOOLS_HARNESS_RUNTIME_WORKBENCHLINK_H
#define NEVERD_TOOLS_HARNESS_RUNTIME_WORKBENCHLINK_H

#include "project/ProjectStore.h"

#include <QJsonArray>
#include <QJsonObject>
#include <QString>
#include <functional>

class QLocalSocket;
class QObject;

namespace neverd::harness::workbench {
using Reply = std::function<void(QJsonObject)>;
/// Verify the saved location and optionally build its navigation \p uri.
/// The receiver still checks the selected project and current state.
bool verifiedLocation(const QJsonObject &record, QString *uri = nullptr);
/// A session-relative address, never a durable link or an edit grant.
QJsonObject attachedLocation(const QJsonObject &record);
/// A document position is scoped to the same live reader, not a desktop RVA.
QJsonObject attachedDocument(const QJsonObject &record,
                             const QJsonObject &page);

/// Only local worker evidence, with a matching saved document page.
QJsonObject desktopDocument(const QJsonObject &record);

void find(QObject *owner, const AnalysisObject &object,
          const QString &operation, const QString &launcher, int timeoutSeconds,
          std::function<void(QJsonArray, QString)> done);
QLocalSocket *send(QObject *owner, const QJsonObject &peer, QJsonObject request,
                   int timeoutSeconds, Reply done);
} // namespace neverd::harness::workbench
#endif // NEVERD_TOOLS_HARNESS_RUNTIME_WORKBENCHLINK_H
