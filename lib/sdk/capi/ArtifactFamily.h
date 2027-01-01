//===- ArtifactFamily.h - Offline artifact selection --------*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//

#ifndef NEVERD_SDK_CAPI_ARTIFACTFAMILY_H
#define NEVERD_SDK_CAPI_ARTIFACTFAMILY_H

#include "neverd/support/FilePath.h"

#include "llvm/ADT/STLExtras.h"
#include "llvm/ADT/StringRef.h"
#include "llvm/Support/JSON.h"

#include <filesystem>
#include <fstream>
#include <optional>
#include <system_error>

namespace neverd::sdk::artifact {

enum class Family { Model, Web, JVM, Python, Lua, Android, IOS };

inline std::optional<Family> family(const std::filesystem::path &Path,
                                    const llvm::json::Object &Request) {
  if (auto Explicit = Request.getString("input_kind")) {
    if (*Explicit == "model")
      return Family::Model;
    if (*Explicit == "web")
      return Family::Web;
    if (*Explicit == "jvm")
      return Family::JVM;
    if (*Explicit == "python")
      return Family::Python;
    if (*Explicit == "lua")
      return Family::Lua;
    if (*Explicit == "android")
      return Family::Android;
    if (*Explicit == "ios")
      return Family::IOS;
    return std::nullopt;
  }
  const auto Filename = llvm::StringRef(pathToUTF8(Path.filename())).lower();
  const auto Extension = llvm::StringRef(pathToUTF8(Path.extension())).lower();
  if (llvm::is_contained({".gguf", ".safetensors", ".onnx", ".pt", ".pth",
                          ".ckpt", ".pkl", ".pickle"},
                         Extension) ||
      llvm::StringRef(Filename).ends_with(".safetensors.index.json"))
    return Family::Model;
  if (llvm::is_contained({".js", ".mjs", ".cjs", ".jsx", ".ts", ".tsx", ".html",
                          ".htm", ".asar", ".zip", ".tgz", ".tar", ".map"},
                         Extension))
    return Family::Web;
  if (Extension == ".class" || Extension == ".jar" || Extension == ".java")
    return Family::JVM;
  if (Extension == ".pyc" || Extension == ".pyz" || Extension == ".py")
    return Family::Python;
  if (Extension == ".lua" || Extension == ".luac" || Extension == ".luau")
    return Family::Lua;
  if (Extension == ".apk" || Extension == ".dex" || Extension == ".smali")
    return Family::Android;
  if (Extension == ".ipa" || Extension == ".app")
    return Family::IOS;
  std::error_code EC;
  if (std::filesystem::is_directory(Path, EC))
    return std::nullopt;
  if (!std::filesystem::is_regular_file(Path, EC))
    return std::nullopt;
  std::ifstream Input(Path, std::ios::binary);
  char Header[8] = {};
  Input.read(Header, sizeof(Header));
  const llvm::StringRef Magic(Header, Input.gcount());
  if (Magic.starts_with("GGUF"))
    return Family::Model;
  if (Magic.starts_with("\x1bLua") || Magic.starts_with("\x1bLJ"))
    return Family::Lua;
  if (Magic.starts_with("dex\n"))
    return Family::Android;
  // Java's magic is also the Mach-O universal magic. Its extension or an
  // explicit kind resolves the collision without overriding a native file.
  return std::nullopt;
}

} // namespace neverd::sdk::artifact

#endif // NEVERD_SDK_CAPI_ARTIFACTFAMILY_H
