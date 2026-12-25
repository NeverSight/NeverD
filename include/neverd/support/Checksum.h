//===- Checksum.h - SHA-256 hex, SHA256SUMS and user data paths -*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// Hex SHA-256 through NeverDDigest, SHA256SUMS lookup, digest checks and the
/// per-user NeverD data directory shared by the updater and signature
/// installer.
///
//===----------------------------------------------------------------------===//

#ifndef NEVERD_SUPPORT_CHECKSUM_H
#define NEVERD_SUPPORT_CHECKSUM_H

#include <cstddef>
#include <filesystem>
#include <memory>
#include <optional>
#include <string>
#include <string_view>

namespace neverd {
class SHA256Stream;
}

namespace neverd::support {

/// Lowercase hex SHA-256 of \p Bytes, using NeverDDigest.
std::string sha256Hex(std::string_view Bytes);

/// Lowercase hex SHA-256 of a finished NeverDDigest stream.
std::string sha256StreamHex(neverd::SHA256Stream &Stream);

/// Lowercase hex SHA-256 of the file at \p Path, or empty on failure.
std::string sha256FileHex(const std::filesystem::path &Path);

/// Writes a download to disk in large blocks and hashes the same bytes with
/// NeverDDigest, so a later SHA-256 check does not re-read the file.
class Sha256FileWriter {
public:
  explicit Sha256FileWriter(const std::filesystem::path &Path);
  Sha256FileWriter(const Sha256FileWriter &) = delete;
  Sha256FileWriter &operator=(const Sha256FileWriter &) = delete;
  ~Sha256FileWriter();

  bool ok() const;
  bool write(const void *Data, std::size_t Size);
  /// Close the file and return the lowercase hex digest, or empty on failure.
  std::string finishHex();
  /// Close and delete the incomplete file.
  void abort();

private:
  struct Impl;
  std::unique_ptr<Impl> Impl_;
};

bool isSha256Hex(std::string_view Text);
std::string lowerSha256Hex(std::string_view Text);

/// Digest recorded for \p FileName in a SHA256SUMS listing. Debian `.deb`
/// names also match the `~nightly` / `.nightly` spelling.
std::optional<std::string> sha256FromSums(std::string_view Sums,
                                          std::string_view FileName);

/// Application Support on macOS, Local AppData on Windows, XDG data on Linux.
std::filesystem::path userNeverDDataDirectory();

std::string envOr(const char *Name, std::string Fallback);

/// Default GitHub Releases listing for NeverSight/NeverD.
std::string defaultGitHubReleasesAPIURL();

} // namespace neverd::support

#endif // NEVERD_SUPPORT_CHECKSUM_H
