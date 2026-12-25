//===- SignatureInstall.h - Locate and install signature trees -*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// Where NeverD looks for the runtime signature tree, and how a downloaded
/// archive is checked and installed. Relative and bundled directories stay
/// first. When they are missing, NEVERD_SIGNATURE_DIR and the user data
/// directory are tried. Downloads never write inside a macOS application
/// bundle.
///
//===----------------------------------------------------------------------===//

#ifndef NEVERD_SIGS_SIGNATUREINSTALL_H
#define NEVERD_SIGS_SIGNATUREINSTALL_H

#include <filesystem>
#include <functional>
#include <string>
#include <string_view>

namespace neverd::sigs {

/// How a caller names the executable-relative candidates.
struct SignatureTreeQuery {
  /// Directory that holds the running program.
  std::filesystem::path ExecutableDir;
  /// CLI also tries signatures/ beside the executable and in the working
  /// directory. The workbench uses only signature/ beside the executable.
  bool LegacyCliPaths = false;
  std::filesystem::path WorkingDirectory;
};

/// True when \p Path is a directory. A dangling symlink is missing.
bool signatureDirectoryPresent(const std::filesystem::path &Path);

/// True when \p Path holds the runtime trees a fallback install must provide.
bool signatureTreeLooksValid(const std::filesystem::path &Path);

/// Writable per-user directory that receives a downloaded or manually
/// extracted tree: Application Support on macOS, Local AppData on Windows,
/// and XDG data on Linux.
std::filesystem::path userSignatureDirectory();

/// System-wide macOS tree, empty on other platforms.
std::filesystem::path systemSignatureDirectory();

/// Relative candidates first, then NEVERD_SIGNATURE_DIR, then the user and
/// optional system data directories. Empty when none of those is usable.
std::filesystem::path resolveSignatureTree(const SignatureTreeQuery &Query);

/// Directory a download or a manual extract should occupy.
std::filesystem::path signatureInstallDirectory();

/// GitHub release tag, archive URL and SHA256SUMS URL. Environment overrides
/// exist for tests and nightly tags.
std::string signatureReleaseTag(std::string_view Version);
std::string signatureArchiveName(std::string_view Version);
std::string signatureArchiveURL(std::string_view Version);
std::string signatureSumsURL(std::string_view Version);

/// Hex digest recorded for \p FileName in a SHA256SUMS listing, or empty.
std::string sha256FromSums(std::string_view Sums, std::string_view FileName);

/// Expected digest from NEVERD_SIGNATURE_SHA256 or from \p Sums. Empty when
/// neither names the archive.
std::string expectedSignatureDigest(std::string_view Sums,
                                    std::string_view ArchiveName);

/// Extract \p Archive into a sibling of \p Destination and rename it into
/// place. The archive may hold the tree at its root or under signature/.
bool installSignatureArchive(const std::filesystem::path &Archive,
                             const std::filesystem::path &Destination,
                             std::string &Error);

/// SHA-256 of a file as lowercase hex, or empty on failure.
using FileDigest = std::function<std::string(const std::filesystem::path &)>;

} // namespace neverd::sigs

#endif // NEVERD_SIGS_SIGNATUREINSTALL_H
