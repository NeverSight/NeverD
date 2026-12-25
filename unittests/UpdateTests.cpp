//===- UpdateTests.cpp - NeverD update core tests -------------------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//

#include "neverd/ReleaseIdentity.h"
#include "neverd/support/Checksum.h"
#include "neverd/update/Update.h"

#include <chrono>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <gtest/gtest.h>
#include <iterator>
#include <map>
#include <string>

using neverd::update::applyPortableArchive;
using neverd::update::assetForMode;
using neverd::update::Channel;
using neverd::update::checkForUpdate;
using neverd::update::compareRelease;
using neverd::update::defaultChannel;
using neverd::update::detectInstallMode;
using neverd::update::expectedAssetDigest;
using neverd::update::fetchAvailableRelease;
using neverd::update::InstallMode;
using neverd::update::installModeCanApply;
using neverd::update::installModeCanDownload;
using neverd::update::installModeIsSystemPackage;
using neverd::update::InstallProbe;
using neverd::update::isNewerRelease;
using neverd::update::macPackageSignatureAccepted;
using neverd::update::macTeamId;
using neverd::update::manifestUrl;
using neverd::update::parseGitHubReleases;
using neverd::update::parseManifest;
using neverd::update::parseReleaseId;
using neverd::update::PortableApplyRequest;
using neverd::update::portableApplyRequestIsSafe;
using neverd::update::portableInstallRoot;
using neverd::update::releasesApiUrl;
using neverd::update::selectedChannel;
using neverd::update::sha256File;
using neverd::update::sha256FromSums;
using neverd::update::sha256Hex;
using neverd::update::sumsAsset;
using neverd::update::swapPortableDirectories;
using neverd::update::systemPackageInstallCommand;
using neverd::update::UpdateAsset;
using neverd::update::updatePathIsSafe;
using neverd::update::UpdateRelease;
using neverd::update::writePortableApplyHelper;

TEST(UpdateVersion, ParsesStableAndNightly) {
  const auto Stable = parseReleaseId("v3389.0.1");
  ASSERT_TRUE(Stable);
  EXPECT_EQ(Stable->Major, 3389u);
  EXPECT_FALSE(Stable->Nightly);

  const auto Nightly = parseReleaseId("3389.0.1-nightly.20261224");
  ASSERT_TRUE(Nightly);
  EXPECT_TRUE(Nightly->Nightly);
  EXPECT_EQ(Nightly->NightlyDate, 20261224u);

  EXPECT_FALSE(parseReleaseId("3389.0"));
  EXPECT_FALSE(parseReleaseId("3389.0.1-rc.1"));
}

TEST(UpdateVersion, OrdersStableAboveNightlyAndNightliesByDate) {
  auto Stable = *parseReleaseId("3389.0.1");
  auto OlderNightly = *parseReleaseId("3389.0.1-nightly.20261224");
  auto NewerNightly = *parseReleaseId("3389.0.1-nightly.20261225");
  auto NextStable = *parseReleaseId("3389.0.2");

  EXPECT_LT(compareRelease(OlderNightly, NewerNightly), 0);
  EXPECT_LT(compareRelease(NewerNightly, Stable), 0);
  EXPECT_LT(compareRelease(Stable, NextStable), 0);
  EXPECT_TRUE(isNewerRelease(OlderNightly, NewerNightly));
  EXPECT_TRUE(isNewerRelease(NewerNightly, Stable));
  EXPECT_FALSE(isNewerRelease(Stable, OlderNightly));
}

TEST(UpdateVersion, SameReleaseIdUsesGitCommit) {
  auto Installed = *parseReleaseId("3389.0.1-nightly.20261224");
  auto Available = Installed;
  Installed.GitCommit = "aaa";
  Available.GitCommit = "aaa";
  EXPECT_FALSE(isNewerRelease(Installed, Available));
  Available.GitCommit = "bbb";
  EXPECT_TRUE(isNewerRelease(Installed, Available));
}

TEST(UpdateChannel, DefaultsFollowTheInstalledStamp) {
  EXPECT_EQ(defaultChannel("nightly"), Channel::Nightly);
  EXPECT_EQ(defaultChannel("stable"), Channel::Stable);
  EXPECT_EQ(defaultChannel("dev"), Channel::Stable);
}

TEST(UpdateManifest, ParsesChannelPointerAndFallsBackToReleases) {
  const char *Manifest = R"({
    "schema": 1,
    "channel": "nightly",
    "tag": "v3389.0.1-nightly.20261225",
    "release_id": "3389.0.1-nightly.20261225",
    "commit": "deadbeef",
    "notes": "Nightly notes",
    "html_url": "https://example.test/nightly",
    "assets": [{
      "name": "NeverD.pkg",
      "url": "https://example.test/NeverD.pkg",
      "size": 12,
      "sha256": "abcd",
      "install_modes": ["MacOSSignedPkg"]
    }]
  })";
  std::string Error;
  const auto Parsed = parseManifest(Manifest, &Error);
  ASSERT_TRUE(Parsed) << Error;
  EXPECT_EQ(Parsed->Version.ReleaseId, "3389.0.1-nightly.20261225");
  EXPECT_EQ(Parsed->Commit, "deadbeef");
  ASSERT_EQ(Parsed->Assets.size(), 1u);
  EXPECT_EQ(Parsed->Assets[0].Name, "NeverD.pkg");

  const char *Releases = R"([
    {"tag_name": "v3389.0.1-nightly.20261225", "draft": false,
     "body": "n", "html_url": "https://example.test/n",
     "assets": [{"name": "NeverD.pkg",
                 "browser_download_url": "https://example.test/NeverD.pkg",
                 "size": 4}]},
    {"tag_name": "v3389.0.1", "draft": false, "prerelease": true,
     "body": "s", "html_url": "https://example.test/s", "assets": []},
    {"tag_name": "v3389.0.2", "draft": true, "body": "draft", "assets": []}
  ])";
  const auto Stable = parseGitHubReleases(Releases, Channel::Stable, &Error);
  ASSERT_TRUE(Stable) << Error;
  EXPECT_EQ(Stable->Version.ReleaseId, "3389.0.1");

  const auto Nightly = parseGitHubReleases(Releases, Channel::Nightly, &Error);
  ASSERT_TRUE(Nightly) << Error;
  // A newer stable of the same base wins on the nightly channel.
  EXPECT_EQ(Nightly->Version.ReleaseId, "3389.0.1");
}

TEST(UpdateSums, HashesAFileWithoutASecondTinyBufferPath) {
  const auto Stamp =
      std::chrono::steady_clock::now().time_since_epoch().count();
  const auto Path =
      std::filesystem::temp_directory_path() /
      ("neverd-sha256-file-hex-" + std::to_string(Stamp) + ".bin");
  {
    std::ofstream Out(Path, std::ios::binary | std::ios::trunc);
    std::string Chunk(64 * 1024, 'a');
    for (int I = 0; I < 20; ++I)
      Out << Chunk;
  }
  const auto FileDigest = neverd::support::sha256FileHex(Path);
  neverd::support::Sha256FileWriter Writer(Path.string() + ".copy");
  ASSERT_TRUE(Writer.ok());
  {
    std::ifstream In(Path, std::ios::binary);
    std::string Bytes((std::istreambuf_iterator<char>(In)),
                      std::istreambuf_iterator<char>());
    ASSERT_TRUE(Writer.write(Bytes.data(), Bytes.size()));
    EXPECT_EQ(Writer.finishHex(), FileDigest);
    EXPECT_EQ(FileDigest, neverd::support::sha256Hex(Bytes));
  }
  std::error_code Error;
  std::filesystem::remove(Path, Error);
  std::filesystem::remove(Path.string() + ".copy", Error);
}

TEST(UpdateSums, ReadsSha256Sums) {
  const char *Sums = "aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa"
                     "aaaaaaa  NeverD.pkg\n"
                     "bbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbb"
                     "bbbbbbb *SHA256SUMS\n";
  const auto Digest = sha256FromSums(Sums, "NeverD.pkg");
  ASSERT_TRUE(Digest);
  EXPECT_EQ(*Digest,
            "aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa");
  EXPECT_FALSE(sha256FromSums(Sums, "missing.pkg"));
  EXPECT_EQ(sha256Hex(""),
            "e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855");
}

TEST(UpdateSums, MatchesOnlyEquivalentDebianNightlyNames) {
  const std::string Digest(64, 'a');
  const auto Sums = Digest + "  packages/NeverD.nightly.deb\n";
  EXPECT_EQ(sha256FromSums(Sums, "NeverD~nightly.deb"), Digest);
  EXPECT_EQ(sha256FromSums(Sums, "NeverD.nightly.deb"), Digest);
  EXPECT_FALSE(sha256FromSums(Sums, "NeverD.deb"));
  EXPECT_FALSE(sha256FromSums(Digest + "  NeverD.deb\n",
                            "NeverD.nightly.deb"));
  EXPECT_FALSE(sha256FromSums(Sums, "NeverD~nightly-other.deb"));
}

TEST(UpdateInstallMode, DetectsPackageAndPortableLayouts) {
  InstallProbe Probe;
  Probe.ExecutablePath = "/Applications/NeverD.app/Contents/MacOS/NeverD";
  Probe.BundlePath = "/Applications/NeverD.app";
  Probe.Exists = [](std::string_view) { return true; };
  Probe.Run = [](const std::vector<std::string> &Command) {
    if (!Command.empty() && Command[0] == "codesign")
      return std::string("Authority=Developer ID Application: NeverSight");
    if (!Command.empty() && Command[0] == "pkgutil")
      return std::string("dev.neversight.neverd");
    if (!Command.empty() && Command[0] == "dpkg")
      return std::string("neverd: /usr/bin/neverd-gui");
    if (!Command.empty() && Command[0] == "pacman")
      return std::string("/usr/bin/neverd-gui is owned by neverd 3389.0.1");
    return std::string();
  };
#ifdef __APPLE__
  EXPECT_EQ(detectInstallMode(Probe), InstallMode::MacOSSignedPkg);
  Probe.BundlePath = "/tmp/NeverD.app";
  Probe.ExecutablePath = "/tmp/NeverD.app/Contents/MacOS/NeverD";
  EXPECT_EQ(detectInstallMode(Probe), InstallMode::MacOSPortableTar);
#elif defined(_WIN32)
  EXPECT_EQ(detectInstallMode(Probe), InstallMode::WindowsPortableZip);
#else
  EXPECT_EQ(detectInstallMode(Probe), InstallMode::LinuxDeb);
  Probe.Run = [](const std::vector<std::string> &Command) {
    if (!Command.empty() && Command[0] == "pacman")
      return std::string("/opt/neverd/bin/neverd-gui is owned by neverd");
    return std::string("no path found");
  };
  EXPECT_EQ(detectInstallMode(Probe), InstallMode::LinuxArch);
  Probe.Run = [](const std::vector<std::string> &) {
    return std::string("no path found");
  };
  EXPECT_EQ(detectInstallMode(Probe), InstallMode::LinuxPortableTar);
#endif
}

TEST(UpdateMacPackage, PinsConfiguredTeamIdAndSkipsWhenUnset) {
  constexpr std::string_view Placeholder = "TEAMID1234";
  EXPECT_TRUE(macPackageSignatureAccepted(
      "Developer ID Installer: NeverSight (TEAMID1234)", Placeholder));
  EXPECT_FALSE(macPackageSignatureAccepted(
      "Developer ID Installer: Other (TEAMIDTEAM)", Placeholder));
  EXPECT_FALSE(macPackageSignatureAccepted("Apple Development", Placeholder));

  EXPECT_TRUE(macPackageSignatureAccepted(
      "Developer ID Installer: Other (TEAMIDTEAM)", {}));
  EXPECT_FALSE(macPackageSignatureAccepted("Apple Development", {}));
  EXPECT_EQ(macTeamId(), neverd::MacTeamId);
  if (macTeamId().empty()) {
    EXPECT_TRUE(macPackageSignatureAccepted(
        "Developer ID Installer: Other (TEAMIDTEAM)"));
  } else {
    EXPECT_TRUE(macPackageSignatureAccepted(
        std::string("Developer ID Installer: NeverSight (") +
        std::string(macTeamId()) + ")"));
  }
}

TEST(UpdateSums, MatchesDebianNightlyTildeAndDotSpellings) {
  const char *Sums =
      "cccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccc  "
      "neverd_3389.0.1~nightly.20261225-1_amd64.deb\n";
  const auto Digest =
      sha256FromSums(Sums, "neverd_3389.0.1.nightly.20261225-1_amd64.deb");
  ASSERT_TRUE(Digest);
  EXPECT_EQ(*Digest,
            "cccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccc");
  EXPECT_EQ(neverd::support::sha256FromSums(
                Sums, "neverd_3389.0.1~nightly.20261225-1_amd64.deb"),
            Digest);
}

TEST(UpdateAssets, SelectsTheArchiveForEachInstallMode) {
  UpdateRelease Release;
  Release.Assets = {
      {"NeverD.pkg", "https://example.test/NeverD.pkg", 1, "", {}},
      {"neverd-macos-arm64.tar.xz",
       "https://example.test/mac.tar.xz",
       1,
       "",
       {}},
      {"neverd-windows-x86_64.zip", "https://example.test/win.zip", 1, "", {}},
      {"neverd-linux-x86_64.tar.xz",
       "https://example.test/linux.tar.xz",
       1,
       "",
       {}},
      {"neverd_1-1_amd64.deb", "https://example.test/neverd.deb", 1, "", {}},
      {"neverd-1-1-x86_64.pkg.tar.zst",
       "https://example.test/arch.pkg.tar.zst",
       1,
       "",
       {}},
  };
  ASSERT_TRUE(assetForMode(Release, InstallMode::MacOSSignedPkg));
  EXPECT_EQ(assetForMode(Release, InstallMode::MacOSSignedPkg)->Name,
            "NeverD.pkg");
  EXPECT_EQ(assetForMode(Release, InstallMode::MacOSPortableTar)->Name,
            "neverd-macos-arm64.tar.xz");
  EXPECT_EQ(assetForMode(Release, InstallMode::WindowsPortableZip)->Name,
            "neverd-windows-x86_64.zip");
  EXPECT_EQ(assetForMode(Release, InstallMode::LinuxPortableTar)->Name,
            "neverd-linux-x86_64.tar.xz");
  EXPECT_EQ(assetForMode(Release, InstallMode::LinuxDeb)->Name,
            "neverd_1-1_amd64.deb");
  EXPECT_EQ(assetForMode(Release, InstallMode::LinuxArch)->Name,
            "neverd-1-1-x86_64.pkg.tar.zst");
}

TEST(UpdateInstallMode, PortableModesCanApplyAndPackagesDownload) {
  EXPECT_TRUE(installModeCanApply(InstallMode::MacOSSignedPkg));
  EXPECT_TRUE(installModeCanApply(InstallMode::WindowsPortableZip));
  EXPECT_TRUE(installModeCanApply(InstallMode::LinuxPortableTar));
  EXPECT_TRUE(installModeCanApply(InstallMode::MacOSPortableTar));
  EXPECT_FALSE(installModeCanApply(InstallMode::LinuxDeb));
  EXPECT_TRUE(installModeCanDownload(InstallMode::LinuxDeb));
  EXPECT_TRUE(installModeIsSystemPackage(InstallMode::LinuxArch));
  EXPECT_EQ(
      systemPackageInstallCommand(InstallMode::LinuxDeb, "/tmp/neverd.deb"),
      "sudo apt install '/tmp/neverd.deb'");
  EXPECT_EQ(systemPackageInstallCommand(InstallMode::LinuxArch,
                                        "/tmp/neverd.pkg.tar.zst"),
            "sudo pacman -U '/tmp/neverd.pkg.tar.zst'");
}

namespace {

std::filesystem::path makeTempDir(const std::string &Name) {
  const auto Root =
      std::filesystem::temp_directory_path() / ("neverd-update-" + Name);
  std::filesystem::remove_all(Root);
  std::filesystem::create_directories(Root);
  return Root;
}

void writeFile(const std::filesystem::path &Path, std::string_view Text) {
  std::filesystem::create_directories(Path.parent_path());
  std::ofstream Out(Path);
  Out << Text;
}

} // namespace

TEST(UpdatePortableApply, RejectsUnsafePathsAndSystemRoots) {
  std::string Error;
  EXPECT_FALSE(updatePathIsSafe("relative/path", &Error));
  EXPECT_FALSE(updatePathIsSafe("/tmp/../etc/passwd", &Error));
  PortableApplyRequest Request;
  Request.Mode = InstallMode::LinuxPortableTar;
  Request.ArchivePath = "/tmp/neverd.tar.xz";
  Request.ArchiveSha256 =
      "aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa";
  Request.InstallRoot = "/opt/neverd";
  Request.HelperDirectory = "/tmp/neverd-updates";
  Request.RelaunchPath = "/opt/neverd/bin/neverd-gui";
  EXPECT_FALSE(portableApplyRequestIsSafe(Request, &Error));
  Request.InstallRoot = "/tmp/NeverD-portable";
  Request.HelperDirectory = "/tmp/NeverD-portable/helper";
  EXPECT_FALSE(portableApplyRequestIsSafe(Request, &Error));
}

TEST(UpdatePortableApply, WritesHelpersThatWaitVerifyAndStayOutsideInstall) {
  const auto Root = makeTempDir("helper");
  PortableApplyRequest Request;
#ifdef _WIN32
  Request.Mode = InstallMode::WindowsPortableZip;
  Request.ArchivePath = (Root / "update.zip").string();
  Request.InstallRoot = (Root / "install").string();
  Request.RelaunchPath = (Root / "install" / "bin" / "neverd-gui.exe").string();
#else
  Request.Mode = InstallMode::LinuxPortableTar;
  Request.ArchivePath = (Root / "update.tar.xz").string();
  Request.InstallRoot = (Root / "install").string();
  Request.RelaunchPath = (Root / "install" / "bin" / "neverd-gui").string();
#endif
  Request.ArchiveSha256 =
      "bbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbb";
  Request.HelperDirectory = (Root / "cache").string();
  Request.GuiPid = 4242;
  Request.WorkerPid = 4343;
  std::filesystem::create_directories(Request.InstallRoot);
  std::string Error;
  const auto Helper = writePortableApplyHelper(Request, &Error);
  ASSERT_TRUE(Helper) << Error;
  EXPECT_EQ(Helper->find(Request.InstallRoot), std::string::npos);
  std::ifstream In(*Helper);
  std::string Script((std::istreambuf_iterator<char>(In)),
                     std::istreambuf_iterator<char>());
  EXPECT_NE(Script.find("4242"), std::string::npos);
  EXPECT_NE(Script.find(Request.ArchiveSha256), std::string::npos);
#ifdef _WIN32
  EXPECT_NE(Script.find("Wait-Process"), std::string::npos);
  EXPECT_NE(Script.find("Expand-Archive"), std::string::npos);
  EXPECT_EQ(Script.find("Invoke-Expression"), std::string::npos);
#else
  EXPECT_NE(Script.find("kill -0"), std::string::npos);
  EXPECT_NE(Script.find("tar -xJf"), std::string::npos);
  EXPECT_EQ(Script.find("eval "), std::string::npos);
#endif
}

TEST(UpdatePortableApply, SwapsDirectoriesAndRollsBackOnFailure) {
  const auto Root = makeTempDir("swap");
  const auto Install = Root / "install";
  const auto Payload = Root / "payload";
  const auto Backup = Root / "backup";
  writeFile(Install / "marker.txt", "old");
  writeFile(Payload / "marker.txt", "new");
  std::string Error;
  ASSERT_TRUE(swapPortableDirectories(Install.string(), Payload.string(),
                                      Backup.string(), &Error))
      << Error;
  std::ifstream In(Install / "marker.txt");
  std::string Text;
  In >> Text;
  EXPECT_EQ(Text, "new");
  EXPECT_FALSE(std::filesystem::exists(Backup));

  writeFile(Install / "marker.txt", "current");
  EXPECT_FALSE(swapPortableDirectories(Install.string(),
                                       (Root / "missing-payload").string(),
                                       Backup.string(), &Error));
  std::ifstream Restored(Install / "marker.txt");
  Restored >> Text;
  EXPECT_EQ(Text, "current");
}

#ifndef _WIN32
TEST(UpdatePortableApply, ExtractsTarAndReplacesThePortableRoot) {
  const auto Root = makeTempDir("apply");
  const auto Install = Root / "install";
  const auto Payload = Root / "payload" / "NeverD";
  const auto Archive = Root / "update.tar.xz";
  writeFile(Install / "bin" / "neverd-gui", "old-gui");
  writeFile(Payload / "bin" / "neverd-gui", "new-gui");
  const auto Tar = std::string("tar -cJf ") + Archive.string() + " -C " +
                   (Root / "payload").string() + " NeverD";
  ASSERT_EQ(std::system(Tar.c_str()), 0);
  PortableApplyRequest Request;
  Request.Mode = InstallMode::LinuxPortableTar;
  Request.ArchivePath = Archive.string();
  Request.ArchiveSha256 = *sha256File(Archive.string());
  Request.InstallRoot = Install.string();
  Request.HelperDirectory = (Root / "cache").string();
  Request.RelaunchPath = (Install / "bin" / "neverd-gui").string();
  std::string Error;
  ASSERT_TRUE(applyPortableArchive(Request, &Error)) << Error;
  std::ifstream In(Install / "bin" / "neverd-gui");
  std::string Text;
  In >> Text;
  EXPECT_EQ(Text, "new-gui");
}
#endif

TEST(UpdatePortableApply, HelperCanSkipRelaunchForCliUpdates) {
  const auto Root = makeTempDir("cli-helper");
  PortableApplyRequest Request;
#ifdef __APPLE__
  Request.Mode = InstallMode::MacOSPortableTar;
  Request.ArchivePath = (Root / "update.tar.xz").string();
  Request.InstallRoot = (Root / "install").string();
#elif defined(_WIN32)
  Request.Mode = InstallMode::WindowsPortableZip;
  Request.ArchivePath = (Root / "update.zip").string();
  Request.InstallRoot = (Root / "install").string();
#else
  Request.Mode = InstallMode::LinuxPortableTar;
  Request.ArchivePath = (Root / "update.tar.xz").string();
  Request.InstallRoot = (Root / "install").string();
#endif
  Request.ArchiveSha256 =
      "bbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbb";
  Request.HelperDirectory = (Root / "cache").string();
  Request.GuiPid = 99;
  Request.Relaunch = false;
  std::filesystem::create_directories(Request.InstallRoot);
  std::string Error;
  ASSERT_TRUE(portableApplyRequestIsSafe(Request, &Error)) << Error;
  const auto Helper = writePortableApplyHelper(Request, &Error);
  ASSERT_TRUE(Helper) << Error;
  std::ifstream In(*Helper);
  std::string Script((std::istreambuf_iterator<char>(In)),
                     std::istreambuf_iterator<char>());
#ifdef _WIN32
  EXPECT_NE(Script.find("IsNullOrWhiteSpace($Relaunch)"), std::string::npos);
#else
  EXPECT_NE(Script.find("if [ -n \"$RELAUNCH\" ]"), std::string::npos);
#endif
}

TEST(UpdatePortableRoot, FindsTheTreeFromCliAndHarnessBinaries) {
#ifdef _WIN32
  EXPECT_EQ(portableInstallRoot("C:\\NeverD\\bin\\neverd.exe"), "C:\\NeverD");
#else
  EXPECT_EQ(portableInstallRoot("/tmp/NeverD/bin/neverd"), "/tmp/NeverD");
  EXPECT_EQ(portableInstallRoot("/tmp/NeverD/bin/neverd-harness-gui"),
            "/tmp/NeverD");
#endif
}

TEST(UpdateCheck, FetchesManifestThenFallsBackToReleases) {
  std::map<std::string, std::string> Pages;
  Pages[manifestUrl(Channel::Stable)] = R"({
      "tag":"v3389.0.9","release_id":"3389.0.9","commit":"abc",
      "notes":"n","html_url":"https://example.test",
      "assets":[{"name":"NeverD.pkg","url":"https://example.test/channel.pkg"}]
    })";
  auto Fetch = [&](std::string_view Url, std::string &Body, std::string *) {
    const auto Found = Pages.find(std::string(Url));
    if (Found == Pages.end())
      return false;
    Body = Found->second;
    return true;
  };
  std::string Error;
  const auto Manifest = fetchAvailableRelease(Channel::Stable, Fetch, &Error);
  ASSERT_TRUE(Manifest) << Error;
  EXPECT_EQ(Manifest->Version.ReleaseId, "3389.0.9");
  ASSERT_EQ(Manifest->Assets.size(), 1u);
  EXPECT_EQ(Manifest->Assets[0].Url, "https://example.test/channel.pkg");

  Pages.clear();
  Pages[releasesApiUrl()] = R"([
      {"tag_name":"v3389.0.8","draft":false,"body":"api",
       "html_url":"https://example.test/api","assets":[
         {"name":"NeverD.pkg","url":"https://example.test/api/assets/1",
          "browser_download_url":"https://example.test/download/NeverD.pkg"},
         {"name":"SHA256SUMS","url":"https://example.test/api/assets/2",
          "browser_download_url":"https://example.test/download/SHA256SUMS"}
       ]},
      {"tag_name":"v3389.0.7","draft":false,"assets":[]}
    ])";
  const auto Fallback = fetchAvailableRelease(Channel::Stable, Fetch, &Error);
  ASSERT_TRUE(Fallback) << Error;
  EXPECT_EQ(Fallback->Version.ReleaseId, "3389.0.8");
  ASSERT_EQ(Fallback->Assets.size(), 2u);
  EXPECT_EQ(Fallback->Assets[0].Url,
            "https://example.test/download/NeverD.pkg");
  ASSERT_NE(sumsAsset(*Fallback), nullptr);
  EXPECT_EQ(sumsAsset(*Fallback)->Url,
            "https://example.test/download/SHA256SUMS");
}

TEST(UpdateCheck, RejectsInvalidMetadataFieldTypes) {
  std::string Error;
  EXPECT_FALSE(parseManifest(R"({"tag":0})", &Error));
  EXPECT_FALSE(Error.empty());
  Error.clear();
  EXPECT_FALSE(parseManifest(
      R"({"release_id":"3389.0.9","assets":[{"name":0}]})", &Error));
  EXPECT_FALSE(Error.empty());
  Error.clear();
  EXPECT_FALSE(parseGitHubReleases(R"([{"tag_name":0}])", Channel::Stable,
                                  &Error));
  EXPECT_FALSE(Error.empty());
  Error.clear();
  EXPECT_FALSE(parseGitHubReleases(
      R"([{"tag_name":"v3389.0.9","assets":[
        {"name":"NeverD.pkg","browser_download_url":0}]}])",
      Channel::Stable, &Error));
  EXPECT_FALSE(Error.empty());

  std::map<std::string, std::string> Pages;
  Pages[manifestUrl(Channel::Stable)] = R"({"tag":0})";
  Pages[releasesApiUrl()] = R"([{"tag_name":"v3389.0.8","assets":[]}])";
  auto Fetch = [&](std::string_view Url, std::string &Body, std::string *) {
    const auto Found = Pages.find(std::string(Url));
    if (Found == Pages.end())
      return false;
    Body = Found->second;
    return true;
  };
  const auto Fallback = fetchAvailableRelease(Channel::Stable, Fetch);
  ASSERT_TRUE(Fallback);
  EXPECT_EQ(Fallback->Version.ReleaseId, "3389.0.8");
}

TEST(UpdateDigest, PrefersAssetShaThenSums) {
  UpdateAsset Asset;
  Asset.Name = "NeverD.pkg";
  Asset.Sha256 =
      "aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa";
  const auto Direct = expectedAssetDigest(Asset);
  ASSERT_TRUE(Direct);
  EXPECT_EQ(*Direct, Asset.Sha256);
  Asset.Sha256.clear();
  const char *Sums =
      "bbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbb  "
      "NeverD.pkg\n";
  const auto FromSums = expectedAssetDigest(Asset, Sums);
  ASSERT_TRUE(FromSums);
  EXPECT_EQ(*FromSums,
            "bbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbb");
}

TEST(UpdateChannel, SelectedChannelHonorsOverride) {
  EXPECT_EQ(selectedChannel("nightly"), Channel::Nightly);
  EXPECT_EQ(selectedChannel("stable"), Channel::Stable);
}
