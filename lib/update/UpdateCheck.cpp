//===- UpdateCheck.cpp - Shared update check and digest selection ---------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//

#include "neverd/support/Checksum.h"
#include "neverd/update/Update.h"

namespace neverd::update {

const UpdateAsset *sumsAsset(const UpdateRelease &Release) {
  for (const auto &Asset : Release.Assets)
    if (Asset.Name == "SHA256SUMS")
      return &Asset;
  return nullptr;
}

std::optional<std::string> expectedAssetDigest(const UpdateAsset &Asset,
                                               std::string_view Sums) {
  if (support::isSha256Hex(Asset.Sha256))
    return support::lowerSha256Hex(Asset.Sha256);
  if (Sums.empty())
    return std::nullopt;
  return sha256FromSums(Sums, Asset.Name);
}

std::optional<UpdateRelease> fetchAvailableRelease(Channel Wanted,
                                                   const UpdateFetchText &Fetch,
                                                   std::string *Error) {
  auto setError = [&](std::string Message) {
    if (Error)
      *Error = std::move(Message);
  };
  if (!Fetch) {
    setError("update fetch is missing");
    return std::nullopt;
  }

  std::string Body;
  std::string FetchError;
  if (Fetch(manifestUrl(Wanted), Body, &FetchError)) {
    if (auto Parsed = parseManifest(Body, Error))
      return Parsed;
  }

  Body.clear();
  FetchError.clear();
  if (!Fetch(releasesApiUrl(), Body, &FetchError)) {
    setError(FetchError.empty() ? "could not fetch update metadata"
                                : std::move(FetchError));
    return std::nullopt;
  }
  return parseGitHubReleases(Body, Wanted, Error);
}

std::optional<UpdateCheck> checkForUpdate(Channel Wanted, InstallMode Mode,
                                          const UpdateFetchText &Fetch,
                                          std::string *Error) {
  auto Installed = installedRelease();
  if (!Installed) {
    if (Error)
      *Error = "this build has no valid release identity";
    return std::nullopt;
  }
  auto Available = fetchAvailableRelease(Wanted, Fetch, Error);
  if (!Available)
    return std::nullopt;
  Available->Version.GitCommit = Available->Commit;
  UpdateCheck Result;
  Result.Installed = *Installed;
  Result.Selected = Wanted;
  Result.Mode = Mode;
  Result.Newer = isNewerRelease(*Installed, Available->Version);
  Result.Available = std::move(Available);
  return Result;
}

} // namespace neverd::update
