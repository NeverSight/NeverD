//===- SignatureInstall.h - Locate and install signature trees -*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// Where NeverD looks for the runtime signature tree, and how a downloaded
/// archive is checked and installed. Portable builds keep their tree next
/// to the executable (next to the .app on macOS). A signed macOS release
/// uses Application Support. No download writes inside the app bundle.
///
//===----------------------------------------------------------------------===//

#ifndef NEVERD_SIGS_SIGNATUREINSTALL_H
#define NEVERD_SIGS_SIGNATUREINSTALL_H

#include <cstdint>
#include <filesystem>
#include <functional>
#include <string>
#include <string_view>

namespace neverd::sigs {

/// How a caller names the executable-relative candidates.
struct SignatureTreeQuery {
  /// Inspect the running program, not the file being analyzed.
  static SignatureTreeQuery
  forExecutable(const std::filesystem::path &Directory);

  /// Directory that holds the running program.
  std::filesystem::path ExecutableDir;
  /// CLI also tries signatures/ beside the executable and in the working
  /// directory. The workbench uses only signature/ beside the executable.
  bool LegacyCliPaths = false;
  std::filesystem::path WorkingDirectory;
  /// Certificate-signed macOS packages, not local linker ad-hoc signatures.
  bool SignedPackage = false;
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

/// Relative candidates first, then NEVERD_SIGNATURE_DIR. Only a signed
/// package falls back to user and system data. Empty when no tree is usable.
std::filesystem::path resolveSignatureTree(const SignatureTreeQuery &Query);

/// Where to install a missing library. Never use a read override as a target.
std::filesystem::path
signatureInstallDirectory(const SignatureTreeQuery &Query);

/// GitHub release tag, archive URL and SHA256SUMS URL. Environment overrides
/// exist for tests and pinned tags. These name the version-pinned fallback
/// used when release discovery is skipped or fails.
std::string signatureReleaseTag(std::string_view Version);
std::string signatureArchiveName(std::string_view Version);
std::string signatureArchiveURL(std::string_view Version);
std::string signatureSumsURL(std::string_view Version);

/// Archive filename and download URLs chosen for one signature fetch.
struct SignatureDownloadSource {
  std::string ArchiveName;
  std::string ArchiveURL;
  /// Empty when the chosen release publishes no SHA256SUMS asset.
  std::string SumsURL;
  /// The archive's size in bytes as the release listing states it, 0 when
  /// the listing does not say (a pinned or overridden URL).
  uint64_t ArchiveSize = 0;
};

/// True when neither NEVERD_SIGNATURE_URL nor NEVERD_SIGNATURE_TAG is set, so
/// the caller should query the GitHub Releases listing before resolving URLs.
bool signatureDownloadNeedsReleaseQuery();

/// GitHub Releases listing URL. NEVERD_SIGNATURE_RELEASES_API_URL overrides
/// the default NeverSight/NeverD listing for local HTTP tests.
std::string signatureReleasesAPIURL();

/// User-Agent sent with the releases listing and the archive download.
std::string signatureGitHubUserAgent(std::string_view Version);

/// Accept header required by the GitHub Releases API.
inline constexpr const char *SignatureGitHubJSONAccept =
    "application/vnd.github+json";

/// Newest non-draft release that publishes a *-signatures.tar.xz asset.
/// Prereleases, including daily nightlies, are eligible. Empty ArchiveURL
/// when \p JSON is unusable or no matching asset is present.
SignatureDownloadSource signatureAssetsFromReleasesJSON(std::string_view JSON);

/// NEVERD_SIGNATURE_URL and NEVERD_SIGNATURE_TAG win. Otherwise use the
/// assets discovered in \p ReleasesJSON, then the version-pinned GitHub URL.
SignatureDownloadSource
resolveSignatureDownload(std::string_view Version,
                         std::string_view ReleasesJSON = {});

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
