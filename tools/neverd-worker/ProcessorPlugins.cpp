//===- ProcessorPlugins.cpp - Workbench processor registration ------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//

#include "ProcessorPlugins.h"

#include "EngineSymbols.h"
#include "common/BundledProcessor.h"

#include "neverd/pipeline/Limits.h"
#include "neverd/sdk/NeverDCAPIPlugin.h"

#include <algorithm>
#include <cstdlib>
#include <fstream>
#include <memory>
#include <set>

namespace neverd::worker {
namespace {
namespace fs = std::filesystem;

struct ProcessorAPI {
  decltype(&neverd_plugins_load_file) load =
      engineSymbol<decltype(load)>("neverd_plugins_load_file");
  decltype(&neverd_plugins_init) init =
      engineSymbol<decltype(init)>("neverd_plugins_init");
  decltype(&neverd_plugins_architecture_json_v1) query =
      engineSymbol<decltype(query)>("neverd_plugins_architecture_json_v1");

  explicit operator bool() const { return load && init && query; }
};

std::string readFile(const fs::path &path, std::size_t limit) {
  std::error_code ec;
  const auto size = fs::file_size(path, ec);
  if (ec || !size || size > limit)
    return {};
  std::ifstream stream(path, std::ios::binary);
  std::string data(size, '\0');
  if (!stream.read(data.data(), size))
    return {};
  return data;
}

fs::path registryFile() {
#ifdef _WIN32
  const auto *name = _wgetenv(L"NEVERD_PROCESSOR_REGISTRY");
#else
  const auto *name = std::getenv("NEVERD_PROCESSOR_REGISTRY");
#endif
  if (!name || !*name || !fs::path(name).is_absolute())
    return {};
  return name;
}

std::vector<std::string> registeredPaths() {
  const auto settings = registryFile();
  const auto bundled = bundledProcessor();
  bool enabled = !bundled.empty();
  std::vector<std::string> paths;
  std::error_code ec;
  if (!settings.empty() && (fs::exists(settings, ec) || ec)) {
    const auto data = readFile(settings, MaxFrameBytes);
    const auto registry = parseJson(data, MaxFrameBytes);
    if (!registry.is_object() || registry.value("version", 0) != 1 ||
        !registry.contains("plugins") || !registry["plugins"].is_array())
      throw Error("invalid_request", "Invalid local processor plugin registry");
    const fs::path entry(std::u8string(bundled.begin(), bundled.end()));
    const auto previous =
        (entry.parent_path() / "../../../sdk/python/examples/zenella.py")
            .lexically_normal();
    for (const auto &item : registry["plugins"]) {
      if (!item.is_object() || !item.contains("enabled") ||
          !item["enabled"].is_boolean())
        throw Error("invalid_request", "Invalid processor registration");
      if (item.contains("bundled")) {
        if (item.contains("path") || item["bundled"] != "Zenella")
          throw Error("invalid_request", "Unknown bundled processor");
        enabled = !bundled.empty() && item["enabled"].get<bool>();
        continue;
      }
      auto path = stringField(
          item, "path", {},
          limits::worker::kEngineExecuteImplOpenPathTextPathStringFieldMax);
      const fs::path file(std::u8string(path.begin(), path.end()));
      if (!file.is_absolute() || file.extension() != ".py" ||
          path.find('\0') != std::string::npos)
        throw Error("invalid_request", "Invalid processor path");
      if (!bundled.empty() && (file == entry || file == previous))
        enabled = item["enabled"].get<bool>();
      else if (item["enabled"].get<bool>())
        paths.push_back(std::move(path));
    }
  }
  if (enabled)
    paths.insert(paths.begin(), bundled);
  // One registration per file: the same processor reached by another
  // spelling, a link or a repeated entry is listed once.
  std::vector<std::string> unique;
  std::set<fs::path> seen;
  for (auto &path : paths) {
    std::error_code error;
    auto key = fs::weakly_canonical(fs::path(std::u8string(path.begin(), path.end())), error);
    if (error)
      key = fs::path(std::u8string(path.begin(), path.end())).lexically_normal();
    if (seen.insert(key).second)
      unique.push_back(std::move(path));
  }
  return unique;
}

using String = std::unique_ptr<const char, decltype(&neverd_free_string)>;
using Session = std::unique_ptr<void, decltype(&neverd_session_destroy)>;

Json probe(const ProcessorAPI &api, const std::string &path,
           const std::string &bytes) {
  Session session(neverd_session_create(), neverd_session_destroy);
  if (!session)
    throw Error("engine_unavailable", "Cannot create processor probe session");
  const auto failure = [&] {
    String error(neverd_last_error(session.get()), neverd_free_string);
    return Error("load_failed", error && *error
                                    ? error.get()
                                    : "Processor plugin unavailable");
  };
  if (!api.load(session.get(), path.c_str()))
    throw failure();
  api.init(session.get());
  constexpr std::string_view request = R"({"schemaVersion":1,"view":"probe"})";
  String result(api.query(session.get(), nullptr,
                          reinterpret_cast<const unsigned char *>(bytes.data()),
                          bytes.size(), request.data(), request.size()),
                neverd_free_string);
  if (!result)
    throw failure();
  auto reply = parseJson(result.get(), MaxFrameBytes);
  if (!reply.value("ok", false))
    throw Error("load_failed", reply.value("error", "Processor probe failed"));
  return reply;
}
} // namespace

std::string bundledProcessor() {
  return ProcessorAPI{} ? tools::bundledZenella() : std::string{};
}

void identifyProcessors(const fs::path &input, Json &rows) {
  const ProcessorAPI api;
  if (!api)
    return;
  std::vector<std::string> paths;
  try {
    paths = registeredPaths();
  } catch (const std::exception &error) {
    rows.push_back({{"loader", "plugin"},
                    {"loadable", false},
                    {"text", "Processor plugins"},
                    {"reason", error.what()}});
    return;
  }
  if (paths.empty())
    return;
  const auto bytes = readFile(input, BytecodeRecoveryInputLimit);
  if (bytes.empty())
    return;
  std::set<std::string> seen;
  Json matches = Json::array();
  for (const auto &path : paths) {
    try {
      const auto reply = probe(api, path, bytes);
      const auto plugin = reply.at("plugin").get<std::string>();
      if (!seen.insert(plugin).second)
        throw Error("invalid_request", "Duplicate processor plugin: " + plugin);
      for (const auto &arch : reply.at("architectures")) {
        const auto id = arch.at("name").get<std::string>();
        if (!seen.insert(plugin + "\0" + id).second)
          continue;
        const bool match = reply.at("match") == id;
        Json row{{"loader", "plugin"},
                 {"plugin", plugin},
                 {"processor", id},
                 {"text", plugin + " — " + id},
                 {"description", arch.at("description")},
                 {"lift", arch.at("lift")},
                 {"graph_only", arch.value("graph_only", false)},
                 {"configuration", arch.value("configuration", "")},
                 {"manual", !match},
                 {"loadable", true}};
        (match ? matches : rows).push_back(std::move(row));
      }
    } catch (const std::exception &error) {
      // A bad registration must never hide the ordinary loaders.
      rows.push_back({{"loader", "plugin"},
                      {"loadable", false},
                      {"text", path},
                      {"reason", error.what()}});
    }
  }
  // Prefer a header-backed native loader. A positive processor probe takes
  // precedence over guesses by extension or the generic binary file loader.
  const auto at = std::find_if(rows.begin(), rows.end(), [](const auto &row) {
    return row.value("loader", "") == "binary" || row.value("by_name", false) ||
           row.value("loader", "") == "plugin";
  });
  rows.insert(at, matches.begin(), matches.end());
}

std::string automaticProcessor(const fs::path &input,
                               const std::function<Json()> &nativeRows) {
  Json candidates = Json::array();
  identifyProcessors(input, candidates);
  const Json *match = nullptr;
  for (const auto &row : candidates) {
    if (!row.value("loadable", false) || row.value("manual", false))
      continue;
    if (match)
      throw Error("load_failed",
                  "Multiple processors match; choose one in Open file");
    // Never override a recognized native format. Do not run identification
    // again for the ordinary case of an empty registry or no match.
    for (const auto &native : nativeRows())
      if (native.value("loadable", false) && !native.value("by_name", false) &&
          native.value("loader", "") != "binary")
        return {};
    match = &row;
  }
  if (!match)
    return {};
  return Json{{"loader", "plugin"},
              {"plugin", match->at("plugin")},
              {"processor", match->at("processor")}}
      .dump();
}

bool hasProcessorSelection(const fs::path &settings) {
  // Avoid importing scripts on a native project's ordinary reopen. The
  // engine remains responsible for validating the entire saved selection.
  const auto text = readFile(settings, MaxFrameBytes);
  if (text.empty())
    return false;
  try {
    const auto choice = parseJson(text, MaxFrameBytes);
    return choice.is_object() && choice.value("loader", Json()) == "plugin";
  } catch (const Error &) {
    return false;
  }
}

void registerProcessors(neverd_session_t session) {
  const ProcessorAPI api;
  if (!api)
    return;
  bool any = false;
  for (const auto &path : registeredPaths())
    any |= api.load(session, path.c_str()) != 0;
  if (any)
    api.init(session);
}

} // namespace neverd::worker
