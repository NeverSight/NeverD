//===- PythonCode.h - The code objects of a Python input --------*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// What NeverD recovers from a Python bytecode input the native loader does
/// not read: each code object's source when it reconstructs one, its
/// instructions with what their operands stand for, and its tables. The
/// engine reads the bytecode and never runs it.
///
//===----------------------------------------------------------------------===//
#ifndef NEVERD_TOOLS_WORKER_PYTHONCODE_H
#define NEVERD_TOOLS_WORKER_PYTHONCODE_H
#include "Protocol.h"

#include <atomic>
#include <cstdint>
#include <filesystem>
#include <string>
namespace neverd::worker {
/// The format the engine's object inspector names \p path by ("python",
/// "elf", ...), or empty when it reads no container there.
std::string inspectedFormat(const std::filesystem::path &path);
/// Whether the engine offers neverd_python_recover_json_v1.
bool offersPythonCode();
/// The engine's language-recovery-v1 report on the Python input at \p path,
/// which had \p openedSize bytes and was last written at \p openedTime when
/// it was opened. Throws input_changed for a file that changed since then,
/// unsupported without the entry point and cancelled once \p cancelled is
/// set; any other outcome is the report's own status.
Json pythonRecovery(const std::filesystem::path &path,
                    std::uintmax_t openedSize,
                    std::filesystem::file_time_type openedTime,
                    const std::atomic<bool> *cancelled = nullptr);
} // namespace neverd::worker
#endif // NEVERD_TOOLS_WORKER_PYTHONCODE_H
