//===- WasmSource.cpp - The C of a WebAssembly input ----------------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// Read a WebAssembly input through the engine's module recovery.
///
//===----------------------------------------------------------------------===//

#include "WasmSource.h"

#include "EngineSymbols.h"

#include <array>
#include <fstream>
#include <string>
#include <system_error>

namespace neverd::worker {
namespace {
using RecoverFunction = const char *(*)(const char *, const char *,
                                        neverd_cancel_probe_fn, void *);

RecoverFunction recoverFunction() {
  return engineSymbol<RecoverFunction>("neverd_wasm_recover_json_v1");
}
} // namespace

bool isWasmModule(const std::filesystem::path &path) {
  std::ifstream in(path, std::ios::binary);
  std::array<char, 4> magic{};
  return in.read(magic.data(), magic.size()) &&
         magic == std::array<char, 4>{'\0', 'a', 's', 'm'};
}

bool offersWasmSource() { return recoverFunction() != nullptr; }

Json wasmRecovery(const std::filesystem::path &path, std::uintmax_t openedSize,
                  std::filesystem::file_time_type openedTime,
                  const Json &options, const std::atomic<bool> *cancelled) {
  const auto recover = recoverFunction();
  if (!recover)
    throw Error("unsupported", "This engine cannot read WebAssembly modules");
  // The module the session opened, before and after the engine reads it.
  const auto checkInput = [&] {
    std::error_code ec;
    if (std::filesystem::file_size(path, ec) != openedSize || ec ||
        std::filesystem::last_write_time(path, ec) != openedTime || ec)
      throw Error("input_changed", "The original input changed; reopen it");
  };
  checkInput();
  const auto utf8 = path.u8string();
  const std::string text(utf8.begin(), utf8.end());
  const auto stop = [](void *context) -> int {
    return static_cast<const std::atomic<bool> *>(context)->load();
  };
  const char *owned =
      recover(text.c_str(), options.dump().c_str(), cancelled ? +stop : nullptr,
              const_cast<std::atomic<bool> *>(cancelled));
  if (!owned)
    throw Error("engine_error", "The engine returned no WebAssembly report");
  const std::string report(owned);
  neverd_free_string(owned);
  checkInput();
  // SDK output, not a transport frame.
  auto value = transport::parseBackendJson(report);
  if (!value.value("ok", false)) {
    const auto reason = value.value("error", std::string("not a module"));
    if (value.value("cancelled", false))
      throw Error("cancelled", reason);
    throw Error("invalid_input", reason);
  }
  value.erase("ok");
  return value;
}
} // namespace neverd::worker
