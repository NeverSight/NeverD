//===- HarnessWorkbenchController.h - Workbench conversations ----*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//

#ifndef NEVERD_TOOLS_HARNESS_APP_HARNESSWORKBENCHCONTROLLER_H
#define NEVERD_TOOLS_HARNESS_APP_HARNESSWORKBENCHCONTROLLER_H

#include "project/ProjectStore.h"

namespace neverd::harness {

struct WorkbenchConversation {
  QString Directory, Name;
  FingerprintResult Input;
};

std::optional<WorkbenchConversation>
resolveWorkbenchConversation(const QString &dataDirectory,
                             const QJsonObject &binding, QString &error);

bool recoverWorkbenchInputs(QJsonObject &conversation, QString &error);

} // namespace neverd::harness

#endif // NEVERD_TOOLS_HARNESS_APP_HARNESSWORKBENCHCONTROLLER_H
