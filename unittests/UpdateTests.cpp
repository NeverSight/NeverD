//===- UpdateTests.cpp - NeverD update core tests -------------------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//

#include "neverd/ReleaseIdentity.h"
#include "neverd/support/Checksum.h"
#include "neverd/update/Update.h"

#include <algorithm>
#include <chrono>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <gtest/gtest.h>
#include <iterator>
#include <map>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

using neverd::update::applyPortableArchive;
using neverd::update::assetForMode;
using neverd::update::Channel;
using neverd::update::checkForUpdate;
using neverd::update::compareRelease;
using neverd::update::compiledHostArch;
using neverd::update::defaultChannel;
using neverd::update::detectInstallMode;
using neverd::update::expectedAssetDigest;
using neverd::update::fetchAvailableRelease;
using neverd::update::HostArch;
using neverd::update::InstallMode;
using neverd::update::installModeCanApply;
using neverd::update::installModeCanDownload;
using neverd::update::installModeIsCli;
using neverd::update::installModeIsPortable;
using neverd::update::installModeIsSystemPackage;
using neverd::update::InstallProbe;
using neverd::update::isNewerRelease;
using neverd::update::macPackageSignatureAccepted;
using neverd::update::macTeamId;
using neverd::update::manifestUrl;
using neverd::update::parseChannel;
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
using neverd::update::UpdateCheck;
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
  EXPECT_EQ(defaultChannel("dev"), Channel::Nightly);
  EXPECT_EQ(defaultChannel(""), Channel::Nightly);
  EXPECT_EQ(defaultChannel("unknown"), Channel::Nightly);
}

TEST(UpdateChannel, ParseChannelFallsBackToNightly) {
  EXPECT_EQ(parseChannel("stable"), Channel::Stable);
  EXPECT_EQ(parseChannel("nightly"), Channel::Nightly);
  EXPECT_EQ(parseChannel(""), Channel::Nightly);
  EXPECT_EQ(parseChannel("dev"), Channel::Nightly);
  EXPECT_EQ(parseChannel("unknown"), Channel::Nightly);
}

TEST(UpdateChannel, CheckDefaultsToNightly) {
  UpdateCheck Check;
  EXPECT_EQ(Check.Selected, Channel::Nightly);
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

TEST(UpdateSums, SkipsMalformedRecordsAndUsesFirstValidMatchingDigest) {
  const std::string Upper(64, 'A');
  const std::string Lower(64, 'a');
  const std::string Other(64, 'b');
  const std::string Target = "packages/NeverD.nightly.deb";
  const std::string Wanted = "release/NeverD~nightly.deb";
  const auto Sums = "# Comment\n" + std::string(63, 'a') + "  " + Target +
                    "\n" + std::string(65, 'a') + "  " + Target + "\n" +
                    std::string(64, 'g') + "  " + Target + "\n" + Upper +
                    "  unrelated.deb\n" + Upper + "x\t" + Target + "\n" +
                    " \t" + Upper + "\t*" + Target + "\r\n" + Other + "  " +
                    Target;
  EXPECT_EQ(sha256FromSums(Sums, Wanted), Lower);
  EXPECT_FALSE(sha256FromSums(Sums, "NeverD.deb"));
  EXPECT_FALSE(sha256FromSums(std::string(64, 'g') + "  " + Target, Wanted));
  EXPECT_FALSE(sha256FromSums(Upper + "x  " + Target, Wanted));
  EXPECT_EQ(sha256FromSums(Other + "\t*" + Target, Wanted), Other);
}

TEST(UpdateSums, MatchesOnlyEquivalentDebianNightlyNames) {
  const std::string Digest(64, 'a');
  const auto Sums = Digest + "  packages/NeverD.nightly.deb\n";
  EXPECT_EQ(sha256FromSums(Sums, "NeverD~nightly.deb"), Digest);
  EXPECT_EQ(sha256FromSums(Sums, "NeverD.nightly.deb"), Digest);
  EXPECT_FALSE(sha256FromSums(Sums, "NeverD.deb"));
  EXPECT_FALSE(sha256FromSums(Digest + "  NeverD.deb\n", "NeverD.nightly.deb"));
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
  Probe.ExecutablePath = "C:/opt/neverd/bin/neverd-gui.exe";
  Probe.Exists = [](std::string_view Path) {
    return Path == "C:/opt/neverd/bin/neverd-gui.exe";
  };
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

TEST(UpdateInstallMode, DetectsStandaloneCliLayoutsWithoutGui) {
  InstallProbe Probe;
  Probe.Run = [](const std::vector<std::string> &) {
    return std::string("no path found");
  };
#ifdef __APPLE__
  Probe.ExecutablePath = "/opt/neverd/bin/neverd";
  Probe.BundlePath.clear();
  Probe.Exists = [](std::string_view Path) {
    return Path == "/opt/neverd/bin/neverd";
  };
  EXPECT_EQ(detectInstallMode(Probe), InstallMode::MacOSCliTar);
  Probe.Exists = [](std::string_view Path) {
    return Path == "/opt/neverd/bin/neverd" ||
           Path == "/opt/neverd/bin/neverd-gui" ||
           Path == "/opt/neverd/NeverD.app";
  };
  EXPECT_EQ(detectInstallMode(Probe), InstallMode::MacOSPortableTar);
#elif defined(_WIN32)
  Probe.ExecutablePath = "C:/opt/neverd/bin/neverd.exe";
  Probe.Exists = [](std::string_view Path) {
    return Path.find("neverd.exe") != std::string_view::npos &&
           Path.find("neverd-gui") == std::string_view::npos;
  };
  EXPECT_EQ(detectInstallMode(Probe), InstallMode::WindowsCliZip);
  Probe.Exists = [](std::string_view Path) {
    return Path == "C:/opt/neverd/bin/neverd.exe" ||
           Path == "C:/opt/neverd/bin/neverd-gui.exe";
  };
  EXPECT_EQ(detectInstallMode(Probe), InstallMode::WindowsPortableZip);
#else
  Probe.ExecutablePath = "/opt/neverd/bin/neverd";
  Probe.Exists = [](std::string_view Path) {
    return Path == "/opt/neverd/bin/neverd";
  };
  EXPECT_EQ(detectInstallMode(Probe), InstallMode::LinuxCliTar);
  Probe.Exists = [](std::string_view Path) {
    return Path == "/opt/neverd/bin/neverd" ||
           Path == "/opt/neverd/bin/neverd-gui";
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

namespace {

UpdateAsset makeAsset(std::string Name, std::vector<std::string> Modes = {}) {
  const auto Url = "https://example.test/" + Name;
  return {std::move(Name), Url, 1, "", std::move(Modes)};
}

UpdateRelease makeRelease(std::vector<UpdateAsset> Assets) {
  UpdateRelease Release;
  Release.Assets = std::move(Assets);
  return Release;
}

void expectAsset(const UpdateRelease &Release, InstallMode Mode, HostArch Arch,
                 std::string_view Name) {
  const auto *Asset = assetForMode(Release, Mode, Arch);
  EXPECT_TRUE(Asset) << Name;
  if (Asset)
    EXPECT_EQ(Asset->Name, Name);
}

void expectNoAsset(const UpdateRelease &Release, InstallMode Mode,
                   HostArch Arch) {
  EXPECT_EQ(assetForMode(Release, Mode, Arch), nullptr);
}

} // namespace

TEST(UpdateAssets, SelectsTheArchiveForEachInstallMode) {
  const auto Release = makeRelease({
      makeAsset("NeverD.pkg"),
      makeAsset("neverd-macos-arm64.tar.xz"),
      makeAsset("neverd-windows-x86_64.zip"),
      makeAsset("neverd-linux-x86_64.tar.xz"),
      makeAsset("neverd_1-1_amd64.deb"),
      makeAsset("neverd-1-1-x86_64.pkg.tar.zst"),
  });
  expectAsset(Release, InstallMode::MacOSSignedPkg, HostArch::X86_64,
              "NeverD.pkg");
  expectAsset(Release, InstallMode::MacOSPortableTar, HostArch::Arm64,
              "neverd-macos-arm64.tar.xz");
  expectAsset(Release, InstallMode::WindowsPortableZip, HostArch::X86_64,
              "neverd-windows-x86_64.zip");
  expectAsset(Release, InstallMode::LinuxPortableTar, HostArch::X86_64,
              "neverd-linux-x86_64.tar.xz");
  expectAsset(Release, InstallMode::LinuxDeb, HostArch::X86_64,
              "neverd_1-1_amd64.deb");
  expectAsset(Release, InstallMode::LinuxArch, HostArch::X86_64,
              "neverd-1-1-x86_64.pkg.tar.zst");
}

TEST(UpdateAssets, CliModesSelectOnlyCliArchives) {
  const auto Release = makeRelease({
      makeAsset("neverd-macos-arm64.tar.xz"),
      makeAsset("neverd-3389.0.1-cli-macos-arm64.tar.xz"),
      makeAsset("neverd-windows-x64.zip"),
      makeAsset("neverd-3389.0.1-cli-windows-x64.zip"),
      makeAsset("neverd-linux-x86_64.tar.xz"),
      makeAsset("neverd-3389.0.1-cli-linux-x86_64.tar.xz"),
      makeAsset("neverd-3389.0.1-cli-linux-arm64.tar.xz"),
  });
  expectAsset(Release, InstallMode::MacOSCliTar, HostArch::Arm64,
              "neverd-3389.0.1-cli-macos-arm64.tar.xz");
  expectAsset(Release, InstallMode::MacOSPortableTar, HostArch::Arm64,
              "neverd-macos-arm64.tar.xz");
  expectAsset(Release, InstallMode::WindowsCliZip, HostArch::X86_64,
              "neverd-3389.0.1-cli-windows-x64.zip");
  expectAsset(Release, InstallMode::WindowsPortableZip, HostArch::X86_64,
              "neverd-windows-x64.zip");
  expectAsset(Release, InstallMode::LinuxCliTar, HostArch::X86_64,
              "neverd-3389.0.1-cli-linux-x86_64.tar.xz");
  expectAsset(Release, InstallMode::LinuxCliTar, HostArch::Arm64,
              "neverd-3389.0.1-cli-linux-arm64.tar.xz");
  expectAsset(Release, InstallMode::LinuxPortableTar, HostArch::X86_64,
              "neverd-linux-x86_64.tar.xz");
  expectNoAsset(makeRelease({makeAsset("neverd-linux-x86_64.tar.xz")}),
                InstallMode::LinuxCliTar, HostArch::X86_64);
  expectNoAsset(
      makeRelease({makeAsset("neverd-3389.0.1-cli-linux-x86_64.tar.xz")}),
      InstallMode::LinuxPortableTar, HostArch::X86_64);

  const auto Manifest = makeRelease({
      makeAsset("neverd-3389.0.1-cli-linux-x86_64.tar.xz", {"LinuxCliTar"}),
      makeAsset("neverd-linux-x86_64.tar.xz", {"LinuxPortableTar"}),
      makeAsset("neverd-3389.0.1-cli-macos-arm64.tar.xz", {"MacOSCliTar"}),
      makeAsset("neverd-macos-arm64.tar.xz", {"MacOSPortableTar"}),
  });
  expectAsset(Manifest, InstallMode::LinuxCliTar, HostArch::X86_64,
              "neverd-3389.0.1-cli-linux-x86_64.tar.xz");
  expectAsset(Manifest, InstallMode::LinuxPortableTar, HostArch::X86_64,
              "neverd-linux-x86_64.tar.xz");
  expectNoAsset(Manifest, InstallMode::LinuxPortableTar, HostArch::Arm64);
}

TEST(UpdateAssets, DefaultSelectionUsesTheCompiledHostArchitecture) {
  const auto Release = makeRelease({
      makeAsset("neverd-windows-arm64.zip"),
      makeAsset("neverd-windows-x64.zip"),
      makeAsset("neverd-linux-arm64.tar.xz"),
      makeAsset("neverd-linux-x86_64.tar.xz"),
  });
  const auto Host = compiledHostArch();
  if (Host == HostArch::X86_64) {
    expectAsset(Release, InstallMode::WindowsPortableZip, Host,
                "neverd-windows-x64.zip");
    EXPECT_EQ(assetForMode(Release, InstallMode::WindowsPortableZip)->Name,
              "neverd-windows-x64.zip");
    EXPECT_EQ(assetForMode(Release, InstallMode::LinuxPortableTar)->Name,
              "neverd-linux-x86_64.tar.xz");
  } else if (Host == HostArch::Arm64) {
    expectAsset(Release, InstallMode::WindowsPortableZip, Host,
                "neverd-windows-arm64.zip");
    EXPECT_EQ(assetForMode(Release, InstallMode::WindowsPortableZip)->Name,
              "neverd-windows-arm64.zip");
    EXPECT_EQ(assetForMode(Release, InstallMode::LinuxPortableTar)->Name,
              "neverd-linux-arm64.tar.xz");
  }
}

TEST(UpdateAssets, MultiArchListsPreferTheHostPackageWhenArmSortsFirst) {
  struct Case {
    InstallMode Mode;
    const char *ArmName;
    const char *X86Name;
    const char *ModeName;
  };
  const Case Cases[] = {
      {InstallMode::WindowsPortableZip, "neverd-windows-arm64.zip",
       "neverd-windows-x64.zip", "WindowsPortableZip"},
      {InstallMode::WindowsPortableZip, "neverd-windows-aarch64.zip",
       "neverd-windows-amd64.zip", "WindowsPortableZip"},
      {InstallMode::LinuxPortableTar, "neverd-linux-arm64.tar.xz",
       "neverd-linux-x86_64.tar.xz", "LinuxPortableTar"},
      {InstallMode::LinuxPortableTar, "neverd-linux-aarch64.tar.xz",
       "neverd-linux-amd64.tar.xz", "LinuxPortableTar"},
      {InstallMode::LinuxDeb, "neverd_1-1_arm64.deb", "neverd_1-1_amd64.deb",
       "LinuxDeb"},
      {InstallMode::LinuxArch, "neverd-1-1-aarch64.pkg.tar.zst",
       "neverd-1-1-x86_64.pkg.tar.zst", "LinuxArch"},
      {InstallMode::MacOSPortableTar, "neverd-macos-arm64.tar.xz",
       "neverd-macos-x86_64.tar.xz", "MacOSPortableTar"},
      {InstallMode::MacOSSignedPkg, "NeverD-arm64.pkg", "NeverD-x64.pkg",
       "MacOSSignedPkg"},
      {InstallMode::MacOSSignedPkg, "NeverD-aarch64.pkg", "NeverD-win64.pkg",
       "MacOSSignedPkg"},
  };

  for (const auto &Item : Cases) {
    const auto Fallback = makeRelease({
        makeAsset(Item.ArmName),
        makeAsset(Item.X86Name),
    });
    expectAsset(Fallback, Item.Mode, HostArch::X86_64, Item.X86Name);
    expectAsset(Fallback, Item.Mode, HostArch::Arm64, Item.ArmName);

    const auto Manifest = makeRelease({
        makeAsset(Item.ArmName, {Item.ModeName}),
        makeAsset(Item.X86Name, {Item.ModeName}),
    });
    expectAsset(Manifest, Item.Mode, HostArch::X86_64, Item.X86Name);
    expectAsset(Manifest, Item.Mode, HostArch::Arm64, Item.ArmName);
  }
}

TEST(UpdateAssets, SignatureArchivesAreNeverSelectedAsPortableTarballs) {
  const auto Fallback = makeRelease({
      makeAsset("neverd-3389.0.1-signatures.tar.xz"),
      makeAsset("NeverD-SIGNATURES.TAR.XZ"),
      makeAsset("neverd-linux-x86_64.tar.xz"),
      makeAsset("neverd-macos-arm64.tar.xz"),
  });
  expectAsset(Fallback, InstallMode::LinuxPortableTar, HostArch::X86_64,
              "neverd-linux-x86_64.tar.xz");
  expectAsset(Fallback, InstallMode::MacOSPortableTar, HostArch::Arm64,
              "neverd-macos-arm64.tar.xz");

  const auto OnlySignatures = makeRelease({
      makeAsset("neverd-3389.0.1-signatures.tar.xz"),
      makeAsset("neverd-nightly-Signatures.tar.xz", {"LinuxPortableTar"}),
      makeAsset("macos-signatures.tar.xz", {"MacOSPortableTar"}),
  });
  expectNoAsset(OnlySignatures, InstallMode::LinuxPortableTar,
                HostArch::X86_64);
  expectNoAsset(OnlySignatures, InstallMode::LinuxPortableTar, HostArch::Arm64);
  expectNoAsset(OnlySignatures, InstallMode::MacOSPortableTar,
                HostArch::X86_64);
  expectNoAsset(OnlySignatures, InstallMode::MacOSPortableTar, HostArch::Arm64);
}

TEST(UpdateAssets, MismatchedArchitectureIsNeverSelected) {
  const auto Fallback = makeRelease({
      makeAsset("neverd-windows-arm64.zip"),
      makeAsset("neverd-linux-aarch64.tar.xz"),
      makeAsset("neverd_1-1_arm64.deb"),
      makeAsset("neverd-1-1-aarch64.pkg.tar.zst"),
      makeAsset("neverd-macos-arm64.tar.xz"),
      makeAsset("NeverD-arm64.pkg"),
  });
  expectNoAsset(Fallback, InstallMode::WindowsPortableZip, HostArch::X86_64);
  expectNoAsset(Fallback, InstallMode::LinuxPortableTar, HostArch::X86_64);
  expectNoAsset(Fallback, InstallMode::LinuxDeb, HostArch::X86_64);
  expectNoAsset(Fallback, InstallMode::LinuxArch, HostArch::X86_64);
  expectNoAsset(Fallback, InstallMode::MacOSPortableTar, HostArch::X86_64);
  expectNoAsset(Fallback, InstallMode::MacOSSignedPkg, HostArch::X86_64);

  const auto Manifest = makeRelease({
      makeAsset("neverd-windows-x64.zip", {"WindowsPortableZip"}),
      makeAsset("neverd-linux-x86_64.tar.xz", {"LinuxPortableTar"}),
      makeAsset("neverd_1-1_amd64.deb", {"LinuxDeb"}),
      makeAsset("neverd-1-1-x86_64.pkg.tar.zst", {"LinuxArch"}),
      makeAsset("neverd-macos-x86_64.tar.xz", {"MacOSPortableTar"}),
      makeAsset("NeverD-x64.pkg", {"MacOSSignedPkg"}),
  });
  expectNoAsset(Manifest, InstallMode::WindowsPortableZip, HostArch::Arm64);
  expectNoAsset(Manifest, InstallMode::LinuxPortableTar, HostArch::Arm64);
  expectNoAsset(Manifest, InstallMode::LinuxDeb, HostArch::Arm64);
  expectNoAsset(Manifest, InstallMode::LinuxArch, HostArch::Arm64);
  expectNoAsset(Manifest, InstallMode::MacOSPortableTar, HostArch::Arm64);
  expectNoAsset(Manifest, InstallMode::MacOSSignedPkg, HostArch::Arm64);
}

TEST(UpdateAssets, NeutralPackagesAreFallbackOnlyWhenHostArchIsAbsent) {
  const auto NeutralOnly = makeRelease({makeAsset("NeverD.pkg")});
  expectAsset(NeutralOnly, InstallMode::MacOSSignedPkg, HostArch::X86_64,
              "NeverD.pkg");
  expectAsset(NeutralOnly, InstallMode::MacOSSignedPkg, HostArch::Arm64,
              "NeverD.pkg");

  const auto NeutralThenHost = makeRelease({
      makeAsset("NeverD.pkg"),
      makeAsset("NeverD-arm64.pkg"),
      makeAsset("NeverD-x64.pkg"),
  });
  expectAsset(NeutralThenHost, InstallMode::MacOSSignedPkg, HostArch::X86_64,
              "NeverD-x64.pkg");
  expectAsset(NeutralThenHost, InstallMode::MacOSSignedPkg, HostArch::Arm64,
              "NeverD-arm64.pkg");

  const auto NeutralAndMismatch = makeRelease({
      makeAsset("NeverD-arm64.pkg"),
      makeAsset("NeverD.pkg"),
  });
  expectAsset(NeutralAndMismatch, InstallMode::MacOSSignedPkg, HostArch::X86_64,
              "NeverD.pkg");
  expectNoAsset(makeRelease({makeAsset("NeverD-arm64.pkg")}),
                InstallMode::MacOSSignedPkg, HostArch::X86_64);
}

TEST(UpdateInstallMode, PortableModesCanApplyAndPackagesDownload) {
  EXPECT_TRUE(installModeCanApply(InstallMode::MacOSSignedPkg));
  EXPECT_TRUE(installModeCanApply(InstallMode::WindowsPortableZip));
  EXPECT_TRUE(installModeCanApply(InstallMode::LinuxPortableTar));
  EXPECT_TRUE(installModeCanApply(InstallMode::MacOSPortableTar));
  EXPECT_TRUE(installModeCanApply(InstallMode::LinuxCliTar));
  EXPECT_TRUE(installModeCanApply(InstallMode::MacOSCliTar));
  EXPECT_TRUE(installModeCanApply(InstallMode::WindowsCliZip));
  EXPECT_TRUE(installModeIsPortable(InstallMode::LinuxCliTar));
  EXPECT_TRUE(installModeIsCli(InstallMode::WindowsCliZip));
  EXPECT_FALSE(installModeIsCli(InstallMode::LinuxPortableTar));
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
  EXPECT_EQ(Script.find("AI skill:"), std::string::npos);
#ifdef _WIN32
  EXPECT_NE(Script.find("Wait-Process"), std::string::npos);
  EXPECT_NE(Script.find("ExtractToDirectory($Archive, $Staging)"),
            std::string::npos);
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

  const char *Bundle[] = {"bin/neverd.exe",
                          "bin/neverd.dll",
                          "bin/neverd-worker.exe",
                          "bin/neverd-mcp.exe",
                          "bin/neverd-web-mcp.exe",
                          "bin/neverd-plugin-host.exe",
                          "bin/skills/neverd-cli/SKILL.md",
                          "bin/skills/neverd-cli/references/offline-web.md"};
  for (const char *Path : Bundle)
    writeFile(Install / Path, "current");
  EXPECT_FALSE(swapPortableDirectories(Install.string(),
                                       (Root / "missing-payload").string(),
                                       Backup.string(), &Error));
  for (const char *Path : Bundle) {
    std::ifstream Restored(Install / Path);
    ASSERT_TRUE(Restored >> Text) << Path;
    EXPECT_EQ(Text, "current") << Path;
  }
}

#if !defined(_WIN32) && !defined(__APPLE__)
TEST(UpdateInstallMode, ReadsThePackageManagersInEnglish) {
  // Both managers translate what they answer, except in the C locale.
  const auto Root = makeTempDir("locale");
  writeFile(Root / "dpkg", "#!/bin/sh\nexit 1\n");
  writeFile(Root / "pacman",
            "#!/bin/sh\nif [ \"$LC_ALL\" = C ]; then\n"
            "  echo \"$2 is owned by neverd 1.0\"\n"
            "else\n  echo \"$2 appartient \303\240 neverd 1.0\"\nfi\n");
  for (const char *Tool : {"dpkg", "pacman"})
    std::filesystem::permissions(Root / Tool,
                                 std::filesystem::perms::owner_all);
  const char *Path = std::getenv("PATH");
  const std::string Before = Path ? Path : "";
  ASSERT_EQ(setenv("PATH", (Root.string() + ":" + Before).c_str(), 1), 0);
  InstallProbe Probe;
  Probe.ExecutablePath = "/opt/neverd/bin/neverd";
  const auto Mode = detectInstallMode(Probe);
  ASSERT_EQ(setenv("PATH", Before.c_str(), 1), 0);
  EXPECT_EQ(Mode, InstallMode::LinuxArch);
}
#endif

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

TEST(UpdatePortableApply, CliSwapPreservesUserDataAndUsesCliMode) {
  const auto Root = makeTempDir("cli-apply");
  const auto Install = Root / "install";
  const auto Payload = Root / "payload" / "neverd-cli";
  const auto Archive = Root / "update.tar.xz";
  writeFile(Install / "bin" / "neverd", "old-cli");
  writeFile(Install / "bin" / "neverd-bytecode", "retired");
  writeFile(Install / "plugins" / "keep.txt", "user-plugin");
  writeFile(Payload / "bin" / "neverd", "new-cli");
  const char *Companions[] = {
#ifdef __APPLE__
      "bin/libneverd.dylib",
#else
      "bin/libneverd.so",
#endif
      "bin/neverd-worker",
      "bin/neverd-mcp",
      "bin/neverd-web-mcp",
      "bin/neverd-plugin-host",
      "bin/skills/neverd-cli/SKILL.md",
      "bin/skills/neverd-cli/references/language-recovery.md"};
  for (const char *Path : Companions) {
    writeFile(Install / Path, "old");
    writeFile(Payload / Path, "new");
  }
  const auto Tar = std::string("tar -cJf ") + Archive.string() + " -C " +
                   (Root / "payload").string() + " neverd-cli";
  ASSERT_EQ(std::system(Tar.c_str()), 0);
  PortableApplyRequest Request;
#ifdef __APPLE__
  Request.Mode = InstallMode::MacOSCliTar;
#else
  Request.Mode = InstallMode::LinuxCliTar;
#endif
  Request.ArchivePath = Archive.string();
  Request.ArchiveSha256 = *sha256File(Archive.string());
  Request.InstallRoot = Install.string();
  Request.HelperDirectory = (Root / "cache").string();
  Request.Relaunch = false;
  std::string Error;
  ASSERT_TRUE(applyPortableArchive(Request, &Error)) << Error;
  std::ifstream In(Install / "bin" / "neverd");
  std::string Text;
  In >> Text;
  EXPECT_EQ(Text, "new-cli");
  EXPECT_FALSE(std::filesystem::exists(Install / "bin" / "neverd-bytecode"));
  for (const char *Path : Companions) {
    std::ifstream Companion(Install / Path);
    ASSERT_TRUE(Companion >> Text) << Path;
    EXPECT_EQ(Text, "new") << Path;
  }
  std::ifstream Plugin(Install / "plugins" / "keep.txt");
  Plugin >> Text;
  EXPECT_EQ(Text, "user-plugin");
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
  Request.ShowCliSkillHint = true;
  std::filesystem::create_directories(Request.InstallRoot);
  std::string Error;
  ASSERT_TRUE(portableApplyRequestIsSafe(Request, &Error)) << Error;
  const auto Helper = writePortableApplyHelper(Request, &Error);
  ASSERT_TRUE(Helper) << Error;
  std::ifstream In(*Helper);
  std::string Script((std::istreambuf_iterator<char>(In)),
                     std::istreambuf_iterator<char>());
  const auto Hint = Script.find("AI skill:");
  ASSERT_NE(Hint, std::string::npos);
  EXPECT_LT(Script.find("bin/skills/neverd-cli/SKILL.md"), Hint);
  EXPECT_LT(Script.find(neverd::update::cliSkillHintReceipt(
                Request.HelperDirectory, Request.InstallRoot)),
            Hint);
#ifdef _WIN32
  EXPECT_LT(Script.find("[IO.Directory]::Move($Payload, $InstallRoot)"), Hint);
  EXPECT_LT(Script.find("[Console]::Error.WriteLine"), Hint);
  EXPECT_NE(Script.find("IsNullOrWhiteSpace($Relaunch)"), std::string::npos);
#else
  EXPECT_LT(Script.find("mv \"$PAYLOAD\" \"$INSTALL_ROOT\""), Hint);
  EXPECT_LT(Script.find("[ -t 2 ]"), Hint);
  EXPECT_NE(Script.find("if [ -n \"$RELAUNCH\" ]"), std::string::npos);
#endif
}

TEST(UpdateInstallMode, DistinguishesWindowsInstallerFromPortableCopies) {
  using neverd::update::detectWindowsInstallMode;
  InstallProbe Probe;
  std::vector<std::string> Files;
  Probe.Exists = [&](std::string_view Path) {
    return std::find(Files.begin(), Files.end(), Path) != Files.end();
  };
  const std::string Root = "C:/Program Files/NeverD";
  Probe.ExecutablePath = R"(C:\Program Files\NeverD\bin\neverd-gui.exe)";
  EXPECT_EQ(detectWindowsInstallMode(Probe), InstallMode::WindowsCliZip);

  Files = {Root + "/bin/neverd.exe"};
  Probe.ExecutablePath = Root + "/bin/neverd.exe";
  EXPECT_EQ(detectWindowsInstallMode(Probe), InstallMode::WindowsCliZip);

  Files.push_back(Root + "/bin/neverd-gui.exe");
  EXPECT_EQ(detectWindowsInstallMode(Probe), InstallMode::WindowsPortableZip);

  // An unrelated installation elsewhere does not change a portable copy.
  Files.push_back("D:/Other/neverd-installer.ini");
  EXPECT_EQ(detectWindowsInstallMode(Probe), InstallMode::WindowsPortableZip);

  Files.push_back(Root + "/neverd-installer.ini");
  for (const char *Name :
       {"neverd.exe", "neverd-gui.exe", "neverd-harness-gui.exe"}) {
    Probe.ExecutablePath = Root + "/bin/" + Name;
    EXPECT_EQ(detectWindowsInstallMode(Probe), InstallMode::WindowsInstaller);
  }
  Probe.ExecutablePath = R"(C:\Program Files\NeverD\bin\neverd-gui.exe)";
  EXPECT_EQ(detectWindowsInstallMode(Probe), InstallMode::WindowsInstaller);

  // Copies installed before the dedicated marker was introduced.
  Files = {Root + "/bin/neverd-gui.exe", Root + "/Uninstall.exe",
           Root + "/neverd-installed-files.txt"};
  EXPECT_EQ(detectWindowsInstallMode(Probe), InstallMode::WindowsInstaller);
  Files.pop_back();
  EXPECT_EQ(detectWindowsInstallMode(Probe), InstallMode::WindowsPortableZip);

  Probe.ExecutablePath.clear();
  EXPECT_EQ(detectWindowsInstallMode(Probe), InstallMode::Unknown);

  EXPECT_TRUE(installModeCanApply(InstallMode::WindowsInstaller));
  EXPECT_TRUE(neverd::update::installModeUsesUpdateHelper(
      InstallMode::WindowsInstaller));
  EXPECT_FALSE(installModeIsPortable(InstallMode::WindowsInstaller));
  EXPECT_FALSE(installModeIsCli(InstallMode::WindowsInstaller));
  EXPECT_EQ(neverd::update::installModeName(InstallMode::WindowsInstaller),
            "WindowsInstaller");
}

TEST(UpdateAssets, WindowsInstallerSelectsOnlyTheMatchingSetupExecutable) {
  for (bool Explicit : {false, true}) {
    const auto Installer = [&](std::string Name) {
      return makeAsset(std::move(Name),
                       Explicit ? std::vector<std::string>{"WindowsInstaller"}
                                : std::vector<std::string>{});
    };
    const auto X64 = Installer("neverd-1.2.3-windows-x64-setup.exe");
    const auto Arm = Installer("neverd-1.2.3-windows-arm64-setup.exe");
    const auto Release = makeRelease({
        makeAsset("neverd-1.2.3-windows-x86_64.zip", {"WindowsPortableZip"}),
        makeAsset("neverd-1.2.3-windows-arm64.zip", {"WindowsPortableZip"}),
        makeAsset("neverd-cli-1.2.3-windows-x64.zip", {"WindowsCliZip"}),
        Arm,
        X64,
        makeAsset("SHA256SUMS"),
    });
    expectAsset(Release, InstallMode::WindowsInstaller, HostArch::X86_64,
                X64.Name);
    expectAsset(Release, InstallMode::WindowsInstaller, HostArch::Arm64,
                Arm.Name);
    expectAsset(Release, InstallMode::WindowsPortableZip, HostArch::X86_64,
                "neverd-1.2.3-windows-x86_64.zip");
    expectAsset(Release, InstallMode::WindowsPortableZip, HostArch::Arm64,
                "neverd-1.2.3-windows-arm64.zip");
    expectAsset(Release, InstallMode::WindowsCliZip, HostArch::X86_64,
                "neverd-cli-1.2.3-windows-x64.zip");

    expectNoAsset(makeRelease({Arm}), InstallMode::WindowsInstaller,
                  HostArch::X86_64);
    expectNoAsset(makeRelease({X64, Arm}), InstallMode::WindowsPortableZip,
                  HostArch::X86_64);
  }
  expectNoAsset(
      makeRelease({
          makeAsset("neverd-1.2.3-windows-x86_64.zip", {"WindowsInstaller"}),
          makeAsset("neverd-1.2.3-windows-x64-setup.exe",
                    {"WindowsPortableZip"}),
          makeAsset("neverd-cli-1.2.3-windows-x64-setup.exe"),
      }),
      InstallMode::WindowsInstaller, HostArch::X86_64);
}

TEST(UpdateWindowsInstaller, BuildsSilentUpgradeArgumentsAndHelper) {
  using neverd::update::windowsInstallerArguments;
  using neverd::update::windowsInstallerUpdateScript;
  using neverd::update::WindowsInstallScope;
#ifdef _WIN32
  const auto Temp = makeTempDir("windows-installer");
  const std::string Base = Temp.generic_string();
#else
  const std::string Base = "/tmp/neverd-windows-installer-test";
#endif
  PortableApplyRequest Request;
  Request.Mode = InstallMode::WindowsInstaller;
  Request.ArchivePath = Base + "/cache/neverd-1.2.3-windows-x64-setup.exe";
  Request.ArchiveSha256 = std::string(64, 'a');
  Request.InstallRoot = Base + "/Program Files/NeverD";
  Request.HelperDirectory = Base + "/cache";
  Request.GuiPid = 1234;
  Request.WorkerPid = 5678;
  Request.RelaunchPath = Request.InstallRoot + "/bin/neverd-gui.exe";

  auto windows = [](std::string Path) {
    std::replace(Path.begin(), Path.end(), '/', '\\');
    return Path;
  };
  std::string Error;
  const auto Machine =
      windowsInstallerArguments(Request, WindowsInstallScope::Machine, &Error);
  ASSERT_TRUE(Machine) << Error;
  EXPECT_EQ(*Machine, "/S /AllUsers /AutoUpdate /RelaunchGUI /D=" +
                          windows(Request.InstallRoot));

  Request.RelaunchPath = Request.InstallRoot + "/bin/neverd-harness-gui.exe";
  const auto Harness =
      windowsInstallerArguments(Request, WindowsInstallScope::User, &Error);
  ASSERT_TRUE(Harness) << Error;
  EXPECT_EQ(*Harness, "/S /CurrentUser /AutoUpdate /RelaunchHarness /D=" +
                          windows(Request.InstallRoot));

  Request.Relaunch = false;
  Request.RelaunchPath.clear();
  Request.InstallRoot += "/";
  const auto Cli =
      windowsInstallerArguments(Request, WindowsInstallScope::User, &Error);
  ASSERT_TRUE(Cli) << Error;
  Request.InstallRoot.pop_back();
  EXPECT_EQ(*Cli,
            "/S /CurrentUser /AutoUpdate /D=" + windows(Request.InstallRoot));

  Request.Relaunch = true;
  Request.RelaunchPath = Request.InstallRoot + "/bin/neverd-gui.exe";
  Request.InstallRoot = Base + "/User's Files/NeverD";
  Request.RelaunchPath = Request.InstallRoot + "/bin/neverd-gui.exe";
  const auto Script = windowsInstallerUpdateScript(Request, &Error);
  ASSERT_TRUE(Script) << Error;
  EXPECT_NE(Script->find("$GuiPid = 1234"), std::string::npos);
  EXPECT_NE(Script->find("$WorkerPid = 5678"), std::string::npos);
  EXPECT_NE(Script->find("User''s Files"), std::string::npos);
  EXPECT_NE(Script->find(Request.ArchiveSha256), std::string::npos);
  EXPECT_LT(Script->find("ComputeHash"),
            Script->find("[System.Diagnostics.Process]::Start"));
  EXPECT_LT(Script->find("Get-Process -Id"), Script->find("ComputeHash"));
  EXPECT_NE(Script->find("$Info.Verb = 'runas'"), std::string::npos);
  EXPECT_EQ(Script->find("ExtractToDirectory"), std::string::npos);
  EXPECT_EQ(Script->find("[IO.Directory]::Move"), std::string::npos);
  EXPECT_NE(Script->find("Administrator permission was declined"),
            std::string::npos);
  EXPECT_NE(Script->find("The current installation was not changed."),
            std::string::npos);
  EXPECT_FALSE(applyPortableArchive(Request, &Error));

  auto Invalid = Request;
  Invalid.ArchivePath = Base + "/cache/neverd-1.2.3-windows-x64.zip";
  EXPECT_FALSE(windowsInstallerUpdateScript(Invalid, &Error));
  Invalid = Request;
  Invalid.InstallRoot += "\" /S";
  EXPECT_FALSE(windowsInstallerUpdateScript(Invalid, &Error));
  Invalid = Request;
  Invalid.InstallRoot += "\n/S";
  EXPECT_FALSE(windowsInstallerUpdateScript(Invalid, &Error));
  Invalid = Request;
  Invalid.RelaunchPath = Base + "/other.exe";
  EXPECT_FALSE(windowsInstallerUpdateScript(Invalid, &Error));
  Invalid = Request;
  Invalid.ArchiveSha256.clear();
  EXPECT_FALSE(windowsInstallerUpdateScript(Invalid, &Error));
  Invalid = Request;
  Invalid.HelperDirectory = Request.InstallRoot + "/cache";
  EXPECT_FALSE(windowsInstallerUpdateScript(Invalid, &Error));
}

TEST(UpdatePortableRoot, FindsTheTreeFromCliAndHarnessBinaries) {
#ifdef _WIN32
  EXPECT_EQ(portableInstallRoot("C:\\NeverD\\bin\\neverd.exe"), "C:\\NeverD");
#else
  EXPECT_EQ(portableInstallRoot("/tmp/NeverD/bin/neverd"), "/tmp/NeverD");
  EXPECT_EQ(portableInstallRoot("/tmp/NeverD/bin/neverd-cli"), "/tmp/NeverD");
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
  EXPECT_FALSE(
      parseGitHubReleases(R"([{"tag_name":0}])", Channel::Stable, &Error));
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

TEST(UpdateChannel, SelectedChannelFollowsTheInstalledStamp) {
  const char *Name = "NEVERD_UPDATE_CHANNEL";
  const auto SetChannel = [Name](const char *Value) {
#ifdef _WIN32
    return _putenv_s(Name, Value ? Value : "");
#else
    return Value ? setenv(Name, Value, 1) : unsetenv(Name);
#endif
  };
  std::optional<std::string> Previous;
  if (const char *Value = std::getenv(Name))
    Previous = Value;
  ASSERT_EQ(SetChannel(nullptr), 0);
  EXPECT_EQ(std::getenv(Name), nullptr);
  EXPECT_EQ(selectedChannel(), defaultChannel(neverd::ReleaseChannel));
  if (std::string_view(neverd::ReleaseChannel) != "stable")
    EXPECT_EQ(selectedChannel(), Channel::Nightly);
  if (Previous)
    EXPECT_EQ(SetChannel(Previous->c_str()), 0);
  EXPECT_STREQ(std::getenv(Name), Previous ? Previous->c_str() : nullptr);
}
