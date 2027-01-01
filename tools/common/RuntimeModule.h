//===- RuntimeModule.h - Locate a loaded module ---------------------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// Resolve an address in the running process, not a path from the input.
//===----------------------------------------------------------------------===//

#ifndef NEVERD_TOOLS_COMMON_RUNTIMEMODULE_H
#define NEVERD_TOOLS_COMMON_RUNTIMEMODULE_H

#include <filesystem>
#include <stdexcept>
#include <string>

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#else
#include <dlfcn.h>
#endif

namespace neverd::tools {

inline std::filesystem::path modulePath(const void *address) {
#ifdef _WIN32
  HMODULE module = nullptr;
  if (!GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS |
                              GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                          reinterpret_cast<LPCWSTR>(address), &module))
    throw std::runtime_error("Cannot locate runtime module");
  std::wstring path(32768, L'\0');
  const auto size = GetModuleFileNameW(module, path.data(), DWORD(path.size()));
  if (!size || size >= path.size())
    throw std::runtime_error("Cannot locate runtime path");
  path.resize(size);
  return path;
#else
  Dl_info module{};
  if (!dladdr(address, &module) || !module.dli_fname)
    throw std::runtime_error("Cannot locate runtime module");
  return std::filesystem::absolute(module.dli_fname);
#endif
}

} // namespace neverd::tools

#endif // NEVERD_TOOLS_COMMON_RUNTIMEMODULE_H
