//===- ScriptRecovery.h - Read-only document reports -----------*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// The workbench and the object reader use the same engine entry points.
//===----------------------------------------------------------------------===//

#ifndef NEVERD_TOOLS_WORKER_SCRIPTRECOVERY_H
#define NEVERD_TOOLS_WORKER_SCRIPTRECOVERY_H

#include "Engine.h"

#include <functional>
#include <string>
#include <string_view>

namespace neverd::worker {

bool scriptOperation(std::string_view operation);
bool scriptAvailable(std::string_view operation);
void advertiseScriptOperations(Json &capabilities);

/// A transport reply may keep the SDK's encoded JVM document. In-process
/// readers instead select a bounded page from the parsed report.
Engine::Reply recoverScript(const std::string &operation, const Json &input,
                            std::function<bool()> cancelled, bool forTransport);

} // namespace neverd::worker

#endif // NEVERD_TOOLS_WORKER_SCRIPTRECOVERY_H
