//===- UpdateTests.cpp - NeverD update core tests -------------------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//

#include "neverd/support/Checksum.h"
#include "neverd/update/Update.h"

#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <gtest/gtest.h>
#include <iterator>

using neverd::update::applyPortableArchive;
using neverd::update::assetForMode;
using neverd::update::Channel;
using neverd::update::compareRelease;
using neverd::update::defaultChannel;
using neverd::update::detectInstallMode;
using neverd::update::InstallMode;
using neverd::update::installModeCanApply;
using neverd::update::installModeCanDownload;
using neverd::update::installModeIsSystemPackage;
using neverd::update::InstallProbe;
using neverd::update::isNewerRelease;
using neverd::update::macPackageSignatureAccepted;
using neverd::update::parseGitHubReleases;
using neverd::update::parseManifest;
using neverd::update::parseReleaseId;
using neverd::update::PortableApplyRequest;
using neverd::update::portableApplyRequestIsSafe;
using neverd::update::sha256File;
using neverd::update::sha256FromSums;
using neverd::update::sha256Hex;
using neverd::update::swapPortableDirectories;
using neverd::update::systemPackageInstallCommand;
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

TEST(UpdateMacPackage, AcceptsPinnedDeveloperIdInstaller) {
  EXPECT_TRUE(macPackageSignatureAccepted(
      "Developer ID Installer: NeverSight (S2Y55Z888N)"));
  EXPECT_FALSE(macPackageSignatureAccepted(
      "Developer ID Installer: Other (TEAMIDTEAM)"));
  EXPECT_FALSE(macPackageSignatureAccepted("Apple Development"));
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
