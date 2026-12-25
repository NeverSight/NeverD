//===- Update.h - Qt-free NeverD update core --------------------*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// Version comparison, channel selection, update manifests, SHA256SUMS and
/// install-mode detection shared by the workbench and later CLI front ends.
///
//===----------------------------------------------------------------------===//

#ifndef NEVERD_UPDATE_UPDATE_H
#define NEVERD_UPDATE_UPDATE_H

#include <cstdint>
#include <functional>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace neverd::update {

enum class Channel { Stable, Nightly };

enum class InstallMode {
  MacOSSignedPkg,
  MacOSPortableTar,
  WindowsPortableZip,
  LinuxPortableTar,
  LinuxDeb,
  LinuxArch,
  Unknown
};

/// A parsed NeverD release identity. Stable releases have NightlyDate 0.
struct ReleaseVersion {
  unsigned Major = 0;
  unsigned Minor = 0;
  unsigned Patch = 0;
  bool Nightly = false;
  unsigned NightlyDate = 0;
  std::string ReleaseId;
  std::string GitCommit;
};

struct UpdateAsset {
  std::string Name;
  std::string Url;
  std::uint64_t Size = 0;
  std::string Sha256;
  std::vector<std::string> InstallModes;
};

struct UpdateRelease {
  std::string Tag;
  std::string Channel;
  ReleaseVersion Version;
  std::string Notes;
  std::string HtmlUrl;
  std::string Commit;
  std::vector<UpdateAsset> Assets;
};

struct InstallProbe {
  std::string ExecutablePath;
  std::string BundlePath;
  std::function<bool(std::string_view Path)> Exists;
  std::function<std::string(const std::vector<std::string> &Command)> Run;
};

/// Parse `3389.0.1` or `3389.0.1-nightly.YYYYMMDD`, with an optional leading v.
std::optional<ReleaseVersion> parseReleaseId(std::string_view Text);

/// Compare two identities. Negative when \p Left is older, zero when they are
/// the same release (including the same commit), positive when \p Left is
/// newer.
int compareRelease(const ReleaseVersion &Left, const ReleaseVersion &Right);

bool isNewerRelease(const ReleaseVersion &Installed,
                    const ReleaseVersion &Available);

Channel parseChannel(std::string_view Text);
std::string_view channelName(Channel Value);
/// Nightly installs follow nightly; every other stamp follows stable.
Channel defaultChannel(std::string_view InstalledChannel);

std::string defaultManifestUrl(Channel Value);
std::string defaultReleasesApiUrl();
std::string manifestUrl(Channel Value);
std::string releasesApiUrl();

std::optional<UpdateRelease> parseManifest(std::string_view Json,
                                           std::string *Error = nullptr);
/// Pick the newest matching GitHub release. Drafts are ignored. Does not use
/// `/releases/latest`.
std::optional<UpdateRelease> parseGitHubReleases(std::string_view Json,
                                                 Channel Wanted,
                                                 std::string *Error = nullptr);

/// SHA-256 hex digest recorded for \p FileName in a SHA256SUMS listing.
std::optional<std::string> sha256FromSums(std::string_view Sums,
                                          std::string_view FileName);

std::string sha256Hex(std::string_view Bytes);
std::optional<std::string> sha256File(std::string_view Path);

InstallMode detectInstallMode(const InstallProbe &Probe);
InstallMode detectInstallMode();
std::string_view installModeName(InstallMode Mode);
bool installModeCanApply(InstallMode Mode);

const UpdateAsset *assetForMode(const UpdateRelease &Release, InstallMode Mode);

/// True when `pkgutil --check-signature` names Developer ID Installer and the
/// pinned NeverD Team ID.
bool macPackageSignatureAccepted(std::string_view CheckSignatureOutput);

inline constexpr const char *MacDeveloperTeamId = "S2Y55Z888N";

} // namespace neverd::update

#endif // NEVERD_UPDATE_UPDATE_H
