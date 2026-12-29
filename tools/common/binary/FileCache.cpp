//===- FileCache.cpp - Read-only file engine cache budgets ---------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// Read cgroup v2 once per opened file. Include every visible ancestor, since
/// a shared parent may be under pressure even when the leaf is mostly empty.
///
//===----------------------------------------------------------------------===//

#include "FileCache.h"

#include "ResourceLimits.h"

#include <algorithm>
#ifdef __linux__
#include <charconv>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <string>
#endif

namespace neverd::binary_tools {
#ifdef __linux__
namespace {
namespace fs = std::filesystem;

std::optional<uint64_t> memoryValue(const fs::path &Path) {
  std::ifstream File(Path);
  std::string Line;
  if (!std::getline(File, Line))
    return std::nullopt;
  uint64_t Bytes;
  const auto *End = Line.data() + Line.size();
  const auto Result = std::from_chars(Line.data(), End, Bytes);
  if (Result.ec != std::errc{} || Result.ptr != End)
    return std::nullopt; // Includes "max".
  return Bytes;
}

// mountinfo escapes whitespace and backslashes with three octal digits.
fs::path mountPath(const std::string &Field) {
  std::string Path;
  for (size_t I = 0; I < Field.size(); ++I) {
    if (Field[I] != '\\') {
      Path += Field[I];
      continue;
    }
    if (Field.size() - I < 4)
      return {};
    const auto *First = Field.data() + I + 1;
    unsigned char Byte;
    const auto Result = std::from_chars(First, First + 3, Byte, 8);
    if (Result.ec != std::errc{} || Result.ptr != First + 3 || !Byte)
      return {};
    Path += static_cast<char>(Byte);
    I += 3;
  }
  return Path;
}

void tighten(std::optional<uint64_t> &Bound, uint64_t Value) {
  if (!Bound || *Bound > Value)
    Bound = Value;
}
} // namespace

std::optional<std::uint64_t> detail::cgroupHeadroom(std::istream &Membership,
                                                    std::istream &Mounts) {
  fs::path Group;
  std::string Line;
  while (std::getline(Membership, Line))
    if (Line.starts_with("0::/")) {
      Group = Line.substr(3);
      break;
    }
  if (Group.empty() ||
      std::find(Group.begin(), Group.end(), "..") != Group.end())
    return {};
  std::optional<std::uint64_t> Available;
  while (std::getline(Mounts, Line)) {
    if (Line.find(" - cgroup2 ") == std::string::npos)
      continue;
    std::istringstream Fields(Line);
    std::string Skip, RootField, MountField;
    if (!(Fields >> Skip >> Skip >> Skip >> RootField >> MountField))
      continue;
    const fs::path Root = mountPath(RootField);
    const fs::path Mount = mountPath(MountField);
    if (!Root.is_absolute() || !Mount.is_absolute())
      continue;
    const fs::path Relative = Group.lexically_relative(Root);
    if (Relative.empty() || *Relative.begin() == "..")
      continue;
    auto Inspect = [&](const fs::path &Dir) {
      auto Limit = memoryValue(Dir / "memory.max");
      if (auto High = memoryValue(Dir / "memory.high"))
        tighten(Limit, *High);
      if (Limit) {
        const auto Used = memoryValue(Dir / "memory.current").value_or(0);
        tighten(Available, *Limit - std::min(Used, *Limit));
      }
    };
    Inspect(Mount);
    auto Dir = Mount;
    for (const auto &Part : Relative)
      if (Part != ".")
        Inspect(Dir /= Part);
  }
  return Available;
}
#endif

FileCache detail::fileCacheFor(std::optional<std::uint64_t> Available) {
  using namespace limits::binary_tools;
  if (!Available)
    return {kFileAnalysisCacheBytes, kFileNamedViewBytes};
  constexpr auto Views = kFileNamedViewBytes / kFileAnalysisCacheBytes;
  static_assert(Views * kFileAnalysisCacheBytes == kFileNamedViewBytes);
  const auto Part =
      *Available / kFileCacheMemoryShare / (kFileAnalysisCacheCount + Views);
  // Zero would opt back into the SDK's larger default.
  const auto Bytes = static_cast<std::size_t>(std::clamp<std::uint64_t>(
      Part, sdk::kMinAnalysisCacheLimit, kFileAnalysisCacheBytes));
  return {Bytes, Bytes * Views};
}

FileCache fileCache() {
#ifdef __linux__
  std::ifstream Membership("/proc/self/cgroup");
  std::ifstream Mounts("/proc/self/mountinfo");
  return detail::fileCacheFor(detail::cgroupHeadroom(Membership, Mounts));
#else
  return detail::fileCacheFor(std::nullopt);
#endif
}
} // namespace neverd::binary_tools
