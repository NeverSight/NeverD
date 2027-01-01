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
  MacOSCliTar,
  WindowsPortableZip,
  WindowsCliZip,
  LinuxPortableTar,
  LinuxCliTar,
  LinuxDeb,
  LinuxArch,
  WindowsInstaller,
  Unknown
};

/// CPU family used when selecting a release asset.
enum class HostArch { X86_64, Arm64, Unknown };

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

/// Paths and process IDs for a portable directory swap. The helper lives
/// outside the install root and never runs unverified archive contents.
/// When \c Relaunch is false, the helper swaps the tree and exits without
/// starting NeverD again (CLI updates).
struct PortableApplyRequest {
  InstallMode Mode = InstallMode::Unknown;
  std::string ArchivePath;
  std::string ArchiveSha256;
  std::string InstallRoot;
  std::string RelaunchPath;
  std::string HelperDirectory;
  std::int64_t GuiPid = 0;
  std::int64_t WorkerPid = 0;
  bool Relaunch = true;
  /// Only the interactive CLI opts into a post-swap message on stderr.
  bool ShowCliSkillHint = false;
};

struct PortableApplyPlan {
  std::string HelperPath;
  std::string StagingDirectory;
  std::string BackupDirectory;
  std::vector<std::string> LaunchCommand;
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
/// Stable installs follow stable; every other stamp follows nightly.
Channel defaultChannel(std::string_view InstalledChannel);

std::string defaultManifestUrl(Channel Value);
std::string defaultReleasesApiUrl();
std::string manifestUrl(Channel Value);
std::string releasesApiUrl();
/// `--channel`, then `NEVERD_UPDATE_CHANNEL`, then the installed stamp.
Channel selectedChannel(std::string_view Override = {});

std::optional<UpdateRelease> parseManifest(std::string_view Json,
                                           std::string *Error = nullptr);
/// Pick the newest matching GitHub release. Drafts are ignored. Does not use
/// `/releases/latest`.
std::optional<UpdateRelease> parseGitHubReleases(std::string_view Json,
                                                 Channel Wanted,
                                                 std::string *Error = nullptr);

/// SHA-256 hex digest recorded for \p FileName in a SHA256SUMS listing.
/// Debian `.deb` names also match the `~nightly` / `.nightly` spelling.
std::optional<std::string> sha256FromSums(std::string_view Sums,
                                          std::string_view FileName);

std::string sha256Hex(std::string_view Bytes);
std::optional<std::string> sha256File(std::string_view Path);

InstallMode detectInstallMode(const InstallProbe &Probe);
/// Windows layout detection, independent of the host running the caller.
InstallMode detectWindowsInstallMode(const InstallProbe &Probe);
InstallMode detectInstallMode();
/// Absolute path of the running executable, or empty when it cannot be read.
std::string currentExecutablePath();
std::string_view installModeName(InstallMode Mode);
bool installModeCanApply(InstallMode Mode);
bool installModeCanDownload(InstallMode Mode);
bool installModeIsSystemPackage(InstallMode Mode);
bool installModeIsPortable(InstallMode Mode);
bool installModeIsCli(InstallMode Mode);
/// Modes applied by the out-of-process helper after NeverD exits.
bool installModeUsesUpdateHelper(InstallMode Mode);

enum class WindowsInstallScope { Machine, User };

/// NSIS arguments for a silent upgrade. /D is unquoted and always last.
std::optional<std::string>
windowsInstallerArguments(const PortableApplyRequest &Request,
                          WindowsInstallScope Scope,
                          std::string *Error = nullptr);

/// Generate the Windows installer helper on any host, for applying and testing.
std::optional<std::string>
windowsInstallerUpdateScript(const PortableApplyRequest &Request,
                             std::string *Error = nullptr);

/// Host CPU family of this binary (`x86_64`, `arm64`, or unknown).
HostArch compiledHostArch();
/// Select the asset for \p Mode. Prefers a filename that matches \p Arch,
/// then an architecture-neutral name such as a universal `.pkg`. Never
/// returns a mismatched architecture or a standalone `*-signatures.tar.xz`.
const UpdateAsset *assetForMode(const UpdateRelease &Release, InstallMode Mode);
const UpdateAsset *assetForMode(const UpdateRelease &Release, InstallMode Mode,
                                HostArch Arch);
const UpdateAsset *sumsAsset(const UpdateRelease &Release);

/// Digest from the asset record, or from a SHA256SUMS listing.
std::optional<std::string> expectedAssetDigest(const UpdateAsset &Asset,
                                               std::string_view Sums = {});

/// Installed identity from the stamped ReleaseId and git commit.
std::optional<ReleaseVersion> installedRelease();

using UpdateFetchText = std::function<bool(
    std::string_view Url, std::string &Body, std::string *Error)>;

/// Manifest first, then the GitHub Releases listing. Does not use
/// `/releases/latest`.
std::optional<UpdateRelease>
fetchAvailableRelease(Channel Wanted, const UpdateFetchText &Fetch,
                      std::string *Error = nullptr);

struct UpdateCheck {
  ReleaseVersion Installed;
  Channel Selected = Channel::Nightly;
  InstallMode Mode = InstallMode::Unknown;
  std::optional<UpdateRelease> Available;
  bool Newer = false;
};

std::optional<UpdateCheck> checkForUpdate(Channel Wanted, InstallMode Mode,
                                          const UpdateFetchText &Fetch,
                                          std::string *Error = nullptr);

/// Configured Apple Team ID, or empty when the build does not pin one.
std::string_view macTeamId();

/// True when `pkgutil --check-signature` names Developer ID Installer.
/// When \p TeamId is non-empty, the output must also contain that Team ID.
/// An empty Team ID skips pinning.
bool macPackageSignatureAccepted(std::string_view CheckSignatureOutput,
                                 std::string_view TeamId = macTeamId());

/// User cache for verified downloads. Honors `NEVERD_UPDATE_CACHE_DIR`.
std::string defaultUpdateCacheDirectory();

/// Per-install acknowledgement in the update cache, shared by the CLI and
/// the portable helper. Claim it atomically by creating the directory.
std::string cliSkillHintReceipt(std::string_view Cache,
                                std::string_view InstallRoot);

/// Portable tree that owns \p ExecutablePath / \p BundlePath.
std::string portableInstallRoot(std::string_view ExecutablePath,
                                std::string_view BundlePath = {});

std::string systemPackageInstallCommand(InstallMode Mode,
                                        std::string_view PackagePath);

/// Reject empty, relative, escaped, or system-managed destinations.
bool updatePathIsSafe(std::string_view Path, std::string *Error = nullptr);
bool portableApplyRequestIsSafe(const PortableApplyRequest &Request,
                                std::string *Error = nullptr);

std::optional<PortableApplyPlan>
planPortableApply(const PortableApplyRequest &Request,
                  std::string *Error = nullptr);

/// Write the helper script for \p Request. Does not launch it.
std::optional<std::string>
writePortableApplyHelper(const PortableApplyRequest &Request,
                         std::string *Error = nullptr);

/// Extract \p ArchivePath into \p Destination using a host archive tool.
bool extractUpdateArchive(std::string_view ArchivePath,
                          std::string_view Destination,
                          std::string *Error = nullptr);

/// Find the payload root inside an extracted archive.
std::string portablePayloadRoot(std::string_view ExtractedDirectory);

/// Rename \p InstallRoot aside, move \p PayloadRoot into place, restore the
/// backup when the second rename fails.
bool swapPortableDirectories(std::string_view InstallRoot,
                             std::string_view PayloadRoot,
                             std::string_view BackupDirectory,
                             std::string *Error = nullptr);

/// Verify, extract, and swap without waiting for a running process. Used by
/// tests and by the helper after the GUI exits.
bool applyPortableArchive(const PortableApplyRequest &Request,
                          std::string *Error = nullptr);

} // namespace neverd::update

#endif // NEVERD_UPDATE_UPDATE_H
