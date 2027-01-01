//===- BundledProcessor.h - Official processor location -------------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// The CLI and analysis worker trust only the entry point shipped alongside
/// their loaded engine. No directory walks or paths from the input or project.
//===----------------------------------------------------------------------===//

#ifndef NEVERD_TOOLS_COMMON_BUNDLEDPROCESSOR_H
#define NEVERD_TOOLS_COMMON_BUNDLEDPROCESSOR_H

#include "RuntimeModule.h"

#include "neverd/sdk/NeverDCAPISession.h"

#include <filesystem>
#include <string>
#include <system_error>

namespace neverd::tools {

inline std::string bundledZenella() {
  namespace fs = std::filesystem;
  fs::path engine;
  try {
    engine = modulePath(reinterpret_cast<const void *>(&neverd_session_create));
  } catch (const std::runtime_error &) {
    return {};
  }
  std::error_code ec;
  auto root = fs::canonical(engine, ec).parent_path();
  if (ec || !root.is_absolute())
    return {};
#ifdef __APPLE__
  if (root.filename() == "Frameworks" &&
      root.parent_path().filename() == "Contents")
    root = root.parent_path() / "Resources";
#endif
  const auto dir = root / "plugins" / "architectures" / "zenella";
  const auto entry = dir / "zenella.py";
  // Reject links out of the package; third-party processors require opt-in.
  if (!fs::is_regular_file(entry, ec) || fs::canonical(entry, ec) != entry ||
      fs::canonical(dir / "decoder", ec) != dir / "decoder")
    return {};
  const auto text = entry.generic_u8string();
  return {text.begin(), text.end()};
}

} // namespace neverd::tools

#endif // NEVERD_TOOLS_COMMON_BUNDLEDPROCESSOR_H
