//===- WasmSource.h - The C of a WebAssembly input --------------*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// The C NeverD recovers from a WebAssembly module, for an input the native
/// loader does not read. The engine reads the module and never runs it.
///
//===----------------------------------------------------------------------===//
#ifndef NEVERD_TOOLS_WORKER_WASMSOURCE_H
#define NEVERD_TOOLS_WORKER_WASMSOURCE_H
#include "Protocol.h"

#include <atomic>
#include <cstdint>
#include <filesystem>
namespace neverd::worker {
/// Whether \p path begins with the WebAssembly binary magic.
bool isWasmModule(const std::filesystem::path &path);
/// Whether the engine offers neverd_wasm_recover_json_v1.
bool offersWasmSource();
/// The engine's report on the module at \p path, which had \p openedSize
/// bytes and was last written at \p openedTime when it was opened, with
/// \p options as neverd_wasm_recover_json_v1 reads them: {"source"?,
/// "functions","data"}. Throws input_changed for a file that changed since
/// then, unsupported without the entry point, cancelled once \p cancelled
/// is set, and invalid_input, with the engine's reason, for anything else
/// the engine refuses.
Json wasmRecovery(const std::filesystem::path &path, std::uintmax_t openedSize,
                  std::filesystem::file_time_type openedTime,
                  const Json &options,
                  const std::atomic<bool> *cancelled = nullptr);
} // namespace neverd::worker
#endif // NEVERD_TOOLS_WORKER_WASMSOURCE_H
