//===- WorkbenchHandoff.h - Same-user desktop transport ---------*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//

#ifndef NEVERD_TOOLS_HARNESS_APP_WORKBENCHHANDOFF_H
#define NEVERD_TOOLS_HARNESS_APP_WORKBENCHHANDOFF_H

#include "project/ProjectStore.h"

#include <functional>
class QLocalSocket;
namespace neverd::harness::workbench {
using Reply = std::function<void(QJsonObject)>;
QString historicalEvidence();
void find(QObject *owner, const AnalysisObject &object,
          const QString &operation, const QString &launcher, int timeoutSeconds,
          std::function<void(QJsonArray, QString)> done);
QLocalSocket *send(QObject *owner, const QJsonObject &peer, QJsonObject request,
                   int timeoutSeconds, Reply done);
} // namespace neverd::harness::workbench
#endif
