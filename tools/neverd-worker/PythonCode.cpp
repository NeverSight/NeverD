//===- PythonCode.cpp - The code objects of a Python input ---------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// Read a Python bytecode input through the engine's language recovery.
///
//===----------------------------------------------------------------------===//

#include "PythonCode.h"

#include "EngineSymbols.h"

#include <string>
#include <system_error>

namespace neverd::worker {
namespace {
using InspectFunction = const char *(*)(const char *, const char *,
                                        neverd_cancel_probe_fn, void *);
using RecoverFunction = const char *(*)(const char *, const char *, int,
                                        neverd_cancel_probe_fn, void *);

std::string utf8Path(const std::filesystem::path &path) {
  const auto text = path.u8string();
  return {text.begin(), text.end()};
}

// The engine's owned report as JSON, freed.
Json owned(const char *report) {
  if (!report)
    throw Error("engine_error", "The engine returned no report");
  const std::string text(report);
  neverd_free_string(report);
  // SDK output, not a transport frame.
  return transport::parseBackendJson(text);
}
} // namespace

std::string inspectedFormat(const std::filesystem::path &path) {
  const auto inspect =
      engineSymbol<InspectFunction>("neverd_object_inspector_json_v1");
  if (!inspect)
    return {};
  try {
    const auto summary =
        owned(inspect(utf8Path(path).c_str(), nullptr, nullptr, nullptr));
    if (summary.value("status", std::string()) != "ok")
      return {};
    const auto found = summary.find("summary");
    return found != summary.end() && found->is_object()
               ? found->value("format", std::string())
               : std::string();
  } catch (const std::exception &) {
    return {};
  }
}

bool offersPythonCode() {
  return engineSymbol<RecoverFunction>("neverd_python_recover_json_v1") !=
         nullptr;
}

Json pythonRecovery(const std::filesystem::path &path,
                    std::uintmax_t openedSize,
                    std::filesystem::file_time_type openedTime,
                    const std::atomic<bool> *cancelled) {
  const auto recover =
      engineSymbol<RecoverFunction>("neverd_python_recover_json_v1");
  if (!recover)
    throw Error("unsupported", "This engine cannot read Python bytecode");
  // The input the session opened, before and after the engine reads it.
  const auto checkInput = [&] {
    std::error_code ec;
    if (std::filesystem::file_size(path, ec) != openedSize || ec ||
        std::filesystem::last_write_time(path, ec) != openedTime || ec)
      throw Error("input_changed", "The original input changed; reopen it");
  };
  checkInput();
  const auto stop = [](void *context) -> int {
    return static_cast<const std::atomic<bool> *>(context)->load();
  };
  auto report = owned(recover(utf8Path(path).c_str(), "auto", -1,
                              cancelled ? +stop : nullptr,
                              const_cast<std::atomic<bool> *>(cancelled)));
  checkInput();
  if (report.value("status", std::string()) == "cancelled")
    throw Error("cancelled", "Python recovery cancelled");
  return report;
}
} // namespace neverd::worker
