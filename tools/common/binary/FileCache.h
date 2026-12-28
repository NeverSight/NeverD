//===- FileCache.h - Read-only file engine cache budgets -------*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// Share a process's visible memory allowance between the file session's
/// retained caches. Workbench and embedded session choices are independent.
///
//===----------------------------------------------------------------------===//

#ifndef NEVERD_TOOLS_COMMON_BINARY_FILECACHE_H
#define NEVERD_TOOLS_COMMON_BINARY_FILECACHE_H

#include <cstddef>
#include <cstdint>
#include <iosfwd>
#include <optional>

namespace neverd::binary_tools {
struct FileCache {
  std::size_t AnalysisBytes;
  std::size_t ViewBytes;
};

FileCache fileCache();
namespace detail {
FileCache fileCacheFor(std::optional<std::uint64_t> Available);
#ifdef __linux__
std::optional<std::uint64_t> cgroupHeadroom(std::istream &Membership,
                                            std::istream &Mounts);
#endif
} // namespace detail
} // namespace neverd::binary_tools

#endif // NEVERD_TOOLS_COMMON_BINARY_FILECACHE_H
