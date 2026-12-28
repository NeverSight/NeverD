//===- ScriptRecovery.cpp - Read-only document reports --------------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// Read documents through optional SDK operations, without executing them.
//===----------------------------------------------------------------------===//

#include "ScriptRecovery.h"
#include "EngineSymbols.h"
#include "WebDocument.h"

#include "neverd/sdk/NeverDCAPISession.h"

#include <algorithm>
#include <filesystem>
#include <limits>
#include <memory>
#include <utility>

namespace neverd::worker {
namespace {
auto jvmRecovery() {
  static auto Recover = engineSymbol<decltype(&neverd_jvm_recover_json_v1)>(
      "neverd_jvm_recover_json_v1");
  return Recover;
}
auto luaRecovery() {
  static auto Recover = engineSymbol<decltype(&neverd_lua_recover_json_v1)>(
      "neverd_lua_recover_json_v1");
  return Recover;
}
auto pythonRecovery() {
  static auto Recover = engineSymbol<decltype(&neverd_python_recover_json_v1)>(
      "neverd_python_recover_json_v1");
  return Recover;
}
auto pythonNativeExport() {
  static auto Export =
      engineSymbol<decltype(&neverd_python_export_native_json_v1)>(
          "neverd_python_export_native_json_v1");
  return Export;
}
auto vmDocument() {
  static auto recover = engineSymbol<decltype(&neverd_vm_document_json_v1)>(
      "neverd_vm_document_json_v1");
  return recover;
}

constexpr std::string_view Operations[] = {
    "jvm_recover",   "python_recover", "python_export_native", "lua_recover",
    "document_wasm", "document_cil",   "document_web"};
} // namespace

bool scriptOperation(std::string_view operation) {
  return std::ranges::find(Operations, operation) != std::end(Operations);
}

bool scriptAvailable(std::string_view operation) {
  if (operation == "jvm_recover")
    return jvmRecovery();
  if (operation == "lua_recover")
    return luaRecovery();
  if (operation == "python_recover")
    return pythonRecovery();
  if (operation == "python_export_native")
    return pythonNativeExport();
  if (operation == "document_wasm" || operation == "document_cil")
    return vmDocument();
  return operation == "document_web" && Engine::identifiesFiles();
}

void advertiseScriptOperations(Json &capabilities) {
  for (const auto op : Operations)
    if (scriptAvailable(op))
      capabilities.push_back(std::string(op));
}

Engine::Reply recoverScript(const std::string &Op, const Json &input,
                            std::function<bool()> cancelled,
                            bool forTransport) {
  const auto path = stringField(input, "path");
  const auto profile = stringField(input, "profile", "auto");
  if (path.empty() || path.find(char(0)) != std::string::npos ||
      profile.find(char(0)) != std::string::npos)
    throw Error("invalid_request",
                "A valid artifact path and profile are required");
  auto stop = [](void *ctx) -> int {
    const auto &probe = *static_cast<const std::function<bool()> *>(ctx);
    return probe && probe();
  };
  const char *raw = nullptr;
  if (Op == "document_web") {
    const std::filesystem::path file(std::u8string(path.begin(), path.end()));
    return {webDocument(file, cancelled), {}};
  }
  if (Op == "document_wasm" || Op == "document_cil") {
    auto recover = vmDocument();
    if (!recover)
      throw Error("unsupported", "This engine does not provide VM documents");
    raw = recover(path.c_str(), Op == "document_wasm" ? "wasm" : "cil", stop,
                  &cancelled);
  } else if (Op == "jvm_recover") {
    auto Recover = jvmRecovery();
    if (!Recover)
      throw Error("unsupported", "This engine does not provide JVM recovery");
    auto Options = input.value("options", Json::object());
    if (!Options.is_object())
      throw Error("invalid_request", "JVM options must be an object");
    raw = Recover(path.c_str(), Options.dump().c_str(), stop, &cancelled);
  } else if (Op == "lua_recover") {
    auto recover = luaRecovery();
    if (!recover)
      throw Error("unsupported", "This engine does not provide Lua recovery");
    raw = recover(path.c_str(), profile.c_str(), stop, &cancelled);
  } else {
    int component = -1;
    if (auto id = input.find("component"); id != input.end()) {
      if (!id->is_number_integer() || *id < -1 ||
          *id > std::numeric_limits<int>::max())
        throw Error("invalid_request", "Invalid Python component ID");
      component = id->get<int>();
    }
    if (Op == "python_export_native") {
      auto exportNative = pythonNativeExport();
      if (!exportNative)
        throw Error("unsupported", "Native component export is unavailable");
      const auto sha = stringField(input, "sha256"),
                 dest = stringField(input, "destination");
      if (component < 0 || sha.size() != 64 || dest.empty() ||
          dest.find(char(0)) != std::string::npos)
        throw Error(
            "invalid_request",
            "Native export requires a component, hash and new file path");
      raw = exportNative(path.c_str(), profile.c_str(), component, sha.c_str(),
                         dest.c_str(), stop, &cancelled);
    } else {
      auto recover = pythonRecovery();
      if (!recover)
        throw Error("unsupported",
                    "This engine does not provide Python recovery");
      raw = recover(path.c_str(), profile.c_str(), component, stop, &cancelled);
    }
  }
  std::unique_ptr<const char, decltype(&neverd_free_string)> result(
      raw, neverd_free_string);
  if (!result)
    throw Error("engine_error", "Script recovery returned no report");
  if (Op == "jvm_recover" && forTransport) {
    if (auto Report = tryEncodeScriptReport(result.get()))
      return {Json{{"status", std::move(Report->Status)}},
              std::make_shared<EncodedJson>(std::move(Report->Payload))};
  }
  return {forTransport ? parseJson(result.get())
                       : transport::parseBackendJson(result.get()),
          {}};
}

} // namespace neverd::worker
