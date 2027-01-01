//===- UpdateManifest.cpp - Manifest and GitHub Releases parsers ----------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//

#include "neverd/support/Checksum.h"
#include "neverd/update/Update.h"

#include <cstddef>
#include <nlohmann/json.hpp>
#include <string_view>

namespace neverd::update {
namespace {

using Json = nlohmann::json;

void setError(std::string *Error, std::string Message) {
  if (Error)
    *Error = std::move(Message);
}

enum class AssetSource { Manifest, GitHubRelease };

std::optional<UpdateAsset> parseAsset(const Json &Value, AssetSource Source) {
  if (!Value.is_object())
    return std::nullopt;
  UpdateAsset Asset;
  Asset.Name = Value.value("name", "");
  if (Source == AssetSource::GitHubRelease) {
    Asset.Url = Value.value("browser_download_url", "");
    if (Asset.Url.empty())
      Asset.Url = Value.value("url", "");
  } else {
    Asset.Url = Value.value("url", Value.value("browser_download_url", ""));
  }
  Asset.Size = Value.value("size", std::uint64_t{0});
  Asset.Sha256 = Value.value("sha256", "");
  if (Value.contains("install_modes") && Value["install_modes"].is_array()) {
    for (const auto &Mode : Value["install_modes"])
      if (Mode.is_string())
        Asset.InstallModes.push_back(Mode.get<std::string>());
  }
  if (Asset.Name.empty() || Asset.Url.empty())
    return std::nullopt;
  return Asset;
}

bool channelAccepts(Channel Wanted, const ReleaseVersion &Version) {
  if (Wanted == Channel::Stable)
    return !Version.Nightly;
  return true;
}

} // namespace

std::string defaultManifestUrl(Channel Value) {
  const char *Pointer = Value == Channel::Nightly ? "update-channel-nightly"
                                                  : "update-channel-stable";
  return std::string(
             "https://github.com/NeverSight/NeverD/releases/download/") +
         Pointer + "/update-manifest.json";
}

std::string defaultReleasesApiUrl() {
  return support::defaultGitHubReleasesAPIURL();
}

std::string manifestUrl(Channel Value) {
  return support::envOr("NEVERD_UPDATE_MANIFEST_URL",
                        defaultManifestUrl(Value));
}

std::string releasesApiUrl() {
  return support::envOr("NEVERD_UPDATE_RELEASES_API_URL",
                        defaultReleasesApiUrl());
}

std::optional<UpdateRelease> parseManifest(std::string_view JsonText,
                                           std::string *Error) try {
  const Json Root = Json::parse(JsonText);
  if (!Root.is_object()) {
    setError(Error, "update manifest is not an object");
    return std::nullopt;
  }
  UpdateRelease Release;
  Release.Tag = Root.value("tag", "");
  Release.Channel = Root.value("channel", "");
  Release.Notes = Root.value("notes", "");
  Release.HtmlUrl = Root.value("html_url", "");
  Release.Commit = Root.value("commit", "");
  const auto Id = Root.value("release_id", Release.Tag);
  auto Version = parseReleaseId(Id);
  if (!Version) {
    setError(Error, "update manifest has no valid release_id");
    return std::nullopt;
  }
  Version->GitCommit = Release.Commit;
  Release.Version = *Version;
  if (Release.Tag.empty())
    Release.Tag = "v" + Version->ReleaseId;
  if (Root.contains("assets") && Root["assets"].is_array()) {
    for (const auto &Item : Root["assets"])
      if (auto Asset = parseAsset(Item, AssetSource::Manifest))
        Release.Assets.push_back(std::move(*Asset));
  }
  return Release;
} catch (const Json::exception &Ex) {
  setError(Error, Ex.what());
  return std::nullopt;
}

std::optional<UpdateRelease> parseGitHubReleases(std::string_view JsonText,
                                                 Channel Wanted,
                                                 std::string *Error) try {
  const Json Root = Json::parse(JsonText);
  if (!Root.is_array()) {
    setError(Error, "GitHub releases payload is not a list");
    return std::nullopt;
  }

  const Json *BestItem = nullptr;
  std::optional<ReleaseVersion> BestVersion;
  for (const auto &Item : Root) {
    if (!Item.is_object() || Item.value("draft", false))
      continue;
    const auto Tag = Item.value("tag_name", "");
    auto Version = parseReleaseId(Tag);
    if (!Version || !channelAccepts(Wanted, *Version))
      continue;
    Version->GitCommit = Item.value("target_commitish", "");
    if (!BestVersion || compareRelease(*Version, *BestVersion) > 0) {
      BestItem = &Item;
      BestVersion = std::move(Version);
    }
  }
  if (!BestItem || !BestVersion) {
    setError(Error, "no matching GitHub release");
    return std::nullopt;
  }

  UpdateRelease Best;
  Best.Tag = BestItem->value("tag_name", "");
  Best.Channel = std::string(channelName(Wanted));
  Best.Notes = BestItem->value("body", "");
  Best.HtmlUrl = BestItem->value("html_url", "");
  Best.Commit = BestItem->value("target_commitish", "");
  BestVersion->GitCommit = Best.Commit;
  Best.Version = *BestVersion;
  if (BestItem->contains("assets") && (*BestItem)["assets"].is_array()) {
    for (const auto &AssetJson : (*BestItem)["assets"])
      if (auto Asset = parseAsset(AssetJson, AssetSource::GitHubRelease))
        Best.Assets.push_back(std::move(*Asset));
  }
  return Best;
} catch (const Json::exception &Ex) {
  setError(Error, Ex.what());
  return std::nullopt;
}

namespace {

char asciiLower(char Char) {
  return (Char >= 'A' && Char <= 'Z') ? static_cast<char>(Char - 'A' + 'a')
                                      : Char;
}

bool isAsciiAlnum(char Char) {
  return (Char >= '0' && Char <= '9') || (Char >= 'A' && Char <= 'Z') ||
         (Char >= 'a' && Char <= 'z');
}

bool endsWithInsensitive(std::string_view Text, std::string_view Suffix) {
  if (Text.size() < Suffix.size())
    return false;
  const auto Offset = Text.size() - Suffix.size();
  for (std::size_t I = 0; I < Suffix.size(); ++I) {
    if (asciiLower(Text[Offset + I]) != asciiLower(Suffix[I]))
      return false;
  }
  return true;
}

bool containsInsensitive(std::string_view Text, std::string_view Needle) {
  if (Needle.empty() || Text.size() < Needle.size())
    return Needle.empty();
  const auto Last = Text.size() - Needle.size();
  for (std::size_t I = 0; I <= Last; ++I) {
    std::size_t J = 0;
    for (; J < Needle.size(); ++J) {
      if (asciiLower(Text[I + J]) != asciiLower(Needle[J]))
        break;
    }
    if (J == Needle.size())
      return true;
  }
  return false;
}

bool containsTokenInsensitive(std::string_view Text, std::string_view Token) {
  if (Token.empty() || Text.size() < Token.size())
    return false;
  const auto Last = Text.size() - Token.size();
  for (std::size_t I = 0; I <= Last; ++I) {
    if (I > 0 && isAsciiAlnum(Text[I - 1]))
      continue;
    if (I + Token.size() < Text.size() && isAsciiAlnum(Text[I + Token.size()]))
      continue;
    std::size_t J = 0;
    for (; J < Token.size(); ++J) {
      if (asciiLower(Text[I + J]) != Token[J])
        break;
    }
    if (J == Token.size())
      return true;
  }
  return false;
}

bool isSignatureArchive(std::string_view Name) {
  return endsWithInsensitive(Name, "-signatures.tar.xz");
}

bool isCliArchive(std::string_view Name) {
  return containsInsensitive(Name, "-cli-");
}

bool installModeIsGuiPortable(InstallMode Mode) {
  return Mode == InstallMode::MacOSPortableTar ||
         Mode == InstallMode::WindowsPortableZip ||
         Mode == InstallMode::LinuxPortableTar;
}

enum class ArchMatch { Host, Neutral, Mismatch };

ArchMatch matchHostArch(std::string_view Name, HostArch Arch) {
  const bool X86 = containsTokenInsensitive(Name, "x86_64") ||
                   containsTokenInsensitive(Name, "amd64") ||
                   containsTokenInsensitive(Name, "x64") ||
                   containsTokenInsensitive(Name, "win64");
  const bool Arm = containsTokenInsensitive(Name, "arm64") ||
                   containsTokenInsensitive(Name, "aarch64") ||
                   containsTokenInsensitive(Name, "armv8");
  if (X86 && Arm)
    return ArchMatch::Mismatch;
  switch (Arch) {
  case HostArch::X86_64:
    if (Arm)
      return ArchMatch::Mismatch;
    return X86 ? ArchMatch::Host : ArchMatch::Neutral;
  case HostArch::Arm64:
    if (X86)
      return ArchMatch::Mismatch;
    return Arm ? ArchMatch::Host : ArchMatch::Neutral;
  case HostArch::Unknown:
    break;
  }
  return (X86 || Arm) ? ArchMatch::Mismatch : ArchMatch::Neutral;
}

bool assetNameMatchesMode(std::string_view Name, InstallMode Mode) {
  if (isSignatureArchive(Name))
    return false;
  if (installModeIsCli(Mode) && !isCliArchive(Name))
    return false;
  if (installModeIsGuiPortable(Mode) && isCliArchive(Name))
    return false;
  switch (Mode) {
  case InstallMode::MacOSSignedPkg:
    return endsWithInsensitive(Name, ".pkg");
  case InstallMode::MacOSPortableTar:
  case InstallMode::MacOSCliTar:
    return endsWithInsensitive(Name, ".tar.xz") &&
           (containsInsensitive(Name, "macos") ||
            containsInsensitive(Name, "darwin"));
  case InstallMode::WindowsPortableZip:
  case InstallMode::WindowsCliZip:
    return endsWithInsensitive(Name, ".zip");
  case InstallMode::WindowsInstaller:
    return endsWithInsensitive(Name, "-setup.exe") &&
           containsInsensitive(Name, "-windows-") && !isCliArchive(Name);
  case InstallMode::LinuxPortableTar:
  case InstallMode::LinuxCliTar:
    return endsWithInsensitive(Name, ".tar.xz") &&
           !containsInsensitive(Name, "macos") &&
           !containsInsensitive(Name, "darwin");
  case InstallMode::LinuxDeb:
    return endsWithInsensitive(Name, ".deb");
  case InstallMode::LinuxArch:
    return endsWithInsensitive(Name, ".pkg.tar.zst");
  case InstallMode::Unknown:
    break;
  }
  return false;
}

bool assetMatchesMode(const UpdateAsset &Asset, InstallMode Mode,
                      std::string_view Wanted) {
  if (isSignatureArchive(Asset.Name))
    return false;
  if (Mode == InstallMode::WindowsInstaller &&
      !assetNameMatchesMode(Asset.Name, Mode))
    return false;
  if (installModeIsCli(Mode) && !isCliArchive(Asset.Name))
    return false;
  if (installModeIsGuiPortable(Mode) && isCliArchive(Asset.Name))
    return false;
  if (!Asset.InstallModes.empty()) {
    for (const auto &Name : Asset.InstallModes)
      if (Name == Wanted)
        return true;
    return false;
  }
  return assetNameMatchesMode(Asset.Name, Mode);
}

} // namespace

HostArch compiledHostArch() {
#if defined(__x86_64__) || defined(_M_X64)
  return HostArch::X86_64;
#elif defined(__aarch64__) || defined(_M_ARM64)
  return HostArch::Arm64;
#else
  return HostArch::Unknown;
#endif
}

const UpdateAsset *assetForMode(const UpdateRelease &Release,
                                InstallMode Mode) {
  return assetForMode(Release, Mode, compiledHostArch());
}

const UpdateAsset *assetForMode(const UpdateRelease &Release, InstallMode Mode,
                                HostArch Arch) {
  const auto Wanted = installModeName(Mode);
  const UpdateAsset *Neutral = nullptr;
  for (const auto &Asset : Release.Assets) {
    if (Asset.Name == "SHA256SUMS" || Asset.Name == "update-manifest.json")
      continue;
    if (!assetMatchesMode(Asset, Mode, Wanted))
      continue;
    switch (matchHostArch(Asset.Name, Arch)) {
    case ArchMatch::Host:
      return &Asset;
    case ArchMatch::Neutral:
      if (!Neutral)
        Neutral = &Asset;
      break;
    case ArchMatch::Mismatch:
      break;
    }
  }
  return Neutral;
}

} // namespace neverd::update
