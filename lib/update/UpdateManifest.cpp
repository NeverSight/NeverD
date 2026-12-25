//===- UpdateManifest.cpp - Manifest and GitHub Releases parsers ----------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//

#include "neverd/update/Update.h"

#include <cstdlib>
#include <nlohmann/json.hpp>

namespace neverd::update {
namespace {

using Json = nlohmann::json;

std::string envOr(const char *Name, std::string Fallback) {
  if (const char *Value = std::getenv(Name); Value && *Value)
    return Value;
  return Fallback;
}

void setError(std::string *Error, std::string Message) {
  if (Error)
    *Error = std::move(Message);
}

std::optional<UpdateAsset> parseAsset(const Json &Value) {
  if (!Value.is_object())
    return std::nullopt;
  UpdateAsset Asset;
  Asset.Name = Value.value("name", "");
  Asset.Url = Value.value("url", Value.value("browser_download_url", ""));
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
  return "https://api.github.com/repos/NeverSight/NeverD/releases?per_page=20";
}

std::string manifestUrl(Channel Value) {
  return envOr("NEVERD_UPDATE_MANIFEST_URL", defaultManifestUrl(Value));
}

std::string releasesApiUrl() {
  return envOr("NEVERD_UPDATE_RELEASES_API_URL", defaultReleasesApiUrl());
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
      if (auto Asset = parseAsset(Item))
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

  std::optional<UpdateRelease> Best;
  for (const auto &Item : Root) {
    if (!Item.is_object() || Item.value("draft", false))
      continue;
    const auto Tag = Item.value("tag_name", "");
    auto Version = parseReleaseId(Tag);
    if (!Version || !channelAccepts(Wanted, *Version))
      continue;
    UpdateRelease Candidate;
    Candidate.Tag = Tag;
    Candidate.Channel = std::string(channelName(Wanted));
    Candidate.Notes = Item.value("body", "");
    Candidate.HtmlUrl = Item.value("html_url", "");
    Candidate.Commit = Item.value("target_commitish", "");
    Version->GitCommit = Candidate.Commit;
    Candidate.Version = *Version;
    if (Item.contains("assets") && Item["assets"].is_array()) {
      for (const auto &AssetJson : Item["assets"])
        if (auto Asset = parseAsset(AssetJson))
          Candidate.Assets.push_back(std::move(*Asset));
    }
    if (!Best || compareRelease(Candidate.Version, Best->Version) > 0)
      Best = std::move(Candidate);
  }
  if (!Best)
    setError(Error, "no matching GitHub release");
  return Best;
}

const UpdateAsset *assetForMode(const UpdateRelease &Release,
                                InstallMode Mode) {
  const auto Wanted = installModeName(Mode);
  const UpdateAsset *Fallback = nullptr;
  for (const auto &Asset : Release.Assets) {
    if (Asset.Name == "SHA256SUMS" || Asset.Name == "update-manifest.json")
      continue;
    if (!Asset.InstallModes.empty()) {
      for (const auto &Name : Asset.InstallModes)
        if (Name == Wanted)
          return &Asset;
      continue;
    }
    if (!Fallback)
      Fallback = &Asset;
    if (Mode == InstallMode::MacOSSignedPkg && Asset.Name.size() >= 4 &&
        Asset.Name.compare(Asset.Name.size() - 4, 4, ".pkg") == 0)
      return &Asset;
  }
  return Fallback;
}

} // namespace neverd::update
