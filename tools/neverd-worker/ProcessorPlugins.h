//===- ProcessorPlugins.h - Workbench processor registration --*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//

#ifndef NEVERD_TOOLS_NEVERD_WORKER_PROCESSORPLUGINS_H
#define NEVERD_TOOLS_NEVERD_WORKER_PROCESSORPLUGINS_H

#include "Protocol.h"

#include "neverd/sdk/NeverDCAPISession.h"

#include <filesystem>
#include <functional>
#include <string>

namespace neverd::worker {

/// Return the built-in installation path without importing any Python.
std::string bundledProcessor();

/// Only the installation and the user's registry may name executable code.
/// Neither project metadata nor a worker RPC is a plugin installation
/// mechanism.
void identifyProcessors(const std::filesystem::path &input, Json &rows);
/// The same positive, unambiguous match for a path opened without a dialog.
std::string automaticProcessor(const std::filesystem::path &input,
                               const std::function<Json()> &nativeRows);
bool hasProcessorSelection(const std::filesystem::path &settings);
void registerProcessors(neverd_session_t session);

} // namespace neverd::worker

#endif // NEVERD_TOOLS_NEVERD_WORKER_PROCESSORPLUGINS_H
