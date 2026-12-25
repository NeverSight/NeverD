//===- UpdateManifest.cpp - Manifest and GitHub Releases parsers ----------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//

#include "neverd/support/Checksum.h"
#include "neverd/update/Update.h"

#include <nlohmann/json.hpp>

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
                                           std::string *Error) {
  Json Root;
  try {
    Root = Json::parse(JsonText);
  } catch (const Json::exception &Ex) {
    setError(Error, Ex.what());
    return std::nullopt;
  }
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
}

std::optional<UpdateRelease> parseGitHubReleases(std::string_view JsonText,
                                                 Channel Wanted,
                                                 std::string *Error) {
  Json Root;
  try {
    Root = Json::parse(JsonText);
  } catch (const Json::exception &Ex) {
    setError(Error, Ex.what());
    return std::nullopt;
  }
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
}

namespace {

bool endsWith(std::string_view Text, std::string_view Suffix) {
  return Text.size() >= Suffix.size() &&
         Text.compare(Text.size() - Suffix.size(), Suffix.size(), Suffix) == 0;
}

std::string lowerCopy(std::string_view Text) {
  std::string Out(Text);
  for (char &Char : Out) {
    if (Char >= 'A' && Char <= 'Z')
      Char = static_cast<char>(Char - 'A' + 'a');
  }
  return Out;
}

bool assetNameMatchesMode(std::string_view Name, InstallMode Mode) {
  const auto Lower = lowerCopy(Name);
  switch (Mode) {
  case InstallMode::MacOSSignedPkg:
    return endsWith(Lower, ".pkg");
  case InstallMode::MacOSPortableTar:
    return endsWith(Lower, ".tar.xz") &&
           (Lower.find("macos") != std::string::npos ||
            Lower.find("darwin") != std::string::npos);
  case InstallMode::WindowsPortableZip:
    return endsWith(Lower, ".zip");
  case InstallMode::LinuxPortableTar:
    return endsWith(Lower, ".tar.xz") &&
           Lower.find("macos") == std::string::npos &&
           Lower.find("darwin") == std::string::npos;
  case InstallMode::LinuxDeb:
    return endsWith(Lower, ".deb");
  case InstallMode::LinuxArch:
    return endsWith(Lower, ".pkg.tar.zst");
  case InstallMode::Unknown:
    break;
  }
  return false;
}

} // namespace

const UpdateAsset *assetForMode(const UpdateRelease &Release,
                                InstallMode Mode) {
  const auto Wanted = installModeName(Mode);
  for (const auto &Asset : Release.Assets) {
    if (Asset.Name == "SHA256SUMS" || Asset.Name == "update-manifest.json")
      continue;
    if (!Asset.InstallModes.empty()) {
      for (const auto &Name : Asset.InstallModes)
        if (Name == Wanted)
          return &Asset;
      continue;
    }
    if (assetNameMatchesMode(Asset.Name, Mode))
      return &Asset;
  }
  return nullptr;
}

} // namespace neverd::update
