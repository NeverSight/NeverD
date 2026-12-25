//===- UpdateTests.cpp - NeverD update core tests -------------------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//

#include "neverd/update/Update.h"

#include <gtest/gtest.h>

using neverd::update::Channel;
using neverd::update::compareRelease;
using neverd::update::defaultChannel;
using neverd::update::detectInstallMode;
using neverd::update::InstallMode;
using neverd::update::InstallProbe;
using neverd::update::isNewerRelease;
using neverd::update::macPackageSignatureAccepted;
using neverd::update::parseGitHubReleases;
using neverd::update::parseManifest;
using neverd::update::parseReleaseId;
using neverd::update::sha256FromSums;
using neverd::update::sha256Hex;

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
