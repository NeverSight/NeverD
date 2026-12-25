//===- SignatureInstallTests.cpp - Signature tree lookup and install -----===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//

#include "gtest/gtest.h"

#include "neverd/sigs/SignatureInstall.h"

#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <string>

using namespace neverd::sigs;

namespace {

class SignatureInstallTest : public ::testing::Test {
protected:
  void SetUp() override {
    Root = std::filesystem::temp_directory_path() /
           ("neverd-signature-install-" +
            std::to_string(reinterpret_cast<uintptr_t>(this)));
    std::filesystem::remove_all(Root);
    std::filesystem::create_directories(Root);
    SavedHome = take("HOME");
    SavedOverride = take("NEVERD_SIGNATURE_DIR");
    SavedXdg = take("XDG_DATA_HOME");
    SavedURL = take("NEVERD_SIGNATURE_URL");
    SavedTag = take("NEVERD_SIGNATURE_TAG");
    SavedSums = take("NEVERD_SIGNATURE_SUMS_URL");
    set("HOME", (Root / "home").string());
    unset("NEVERD_SIGNATURE_DIR");
    unset("XDG_DATA_HOME");
    unset("NEVERD_SIGNATURE_URL");
    unset("NEVERD_SIGNATURE_TAG");
    unset("NEVERD_SIGNATURE_SUMS_URL");
    std::filesystem::create_directories(Root / "home");
  }

  void TearDown() override {
    restore("HOME", SavedHome);
    restore("NEVERD_SIGNATURE_DIR", SavedOverride);
    restore("XDG_DATA_HOME", SavedXdg);
    restore("NEVERD_SIGNATURE_URL", SavedURL);
    restore("NEVERD_SIGNATURE_TAG", SavedTag);
    restore("NEVERD_SIGNATURE_SUMS_URL", SavedSums);
    std::filesystem::remove_all(Root);
  }

  static std::string take(const char *Name) {
    const char *Value = std::getenv(Name);
    return Value ? Value : std::string();
  }
  static void set(const char *Name, const std::string &Value) {
#ifdef _WIN32
    _putenv_s(Name, Value.c_str());
#else
    setenv(Name, Value.c_str(), 1);
#endif
  }
  static void unset(const char *Name) {
#ifdef _WIN32
    _putenv_s(Name, "");
#else
    unsetenv(Name);
#endif
  }
  static void restore(const char *Name, const std::string &Value) {
    if (Value.empty())
      unset(Name);
    else
      set(Name, Value);
  }

  void makeTree(const std::filesystem::path &Path, bool Valid = true) {
    std::filesystem::create_directories(Path);
    if (!Valid)
      return;
    for (const char *Name : {"pe", "elf", "macho", "features"})
      std::filesystem::create_directories(Path / Name);
  }

  std::filesystem::path Root;
  std::string SavedHome, SavedOverride, SavedXdg, SavedURL, SavedTag, SavedSums;
};

TEST_F(SignatureInstallTest, RelativeTreeWinsOverFallback) {
  const auto Exe = Root / "bin";
  makeTree(Exe / "signature");
  makeTree(userSignatureDirectory());
  SignatureTreeQuery Query;
  Query.ExecutableDir = Exe;
  EXPECT_EQ(resolveSignatureTree(Query), Exe / "signature");
}

TEST_F(SignatureInstallTest, DanglingRelativeSymlinkIsMissing) {
  const auto Exe = Root / "bin";
  std::filesystem::create_directories(Exe);
  std::filesystem::create_symlink(Root / "missing", Exe / "signature");
  makeTree(userSignatureDirectory());
  SignatureTreeQuery Query;
  Query.ExecutableDir = Exe;
  EXPECT_EQ(resolveSignatureTree(Query), userSignatureDirectory());
}

TEST_F(SignatureInstallTest, EnvironmentFallbackRequiresAValidTree) {
  const auto Exe = Root / "bin";
  std::filesystem::create_directories(Exe);
  const auto Override = Root / "override";
  makeTree(Override, false);
  set("NEVERD_SIGNATURE_DIR", Override.string());
  SignatureTreeQuery Query;
  Query.ExecutableDir = Exe;
  EXPECT_TRUE(resolveSignatureTree(Query).empty());
  makeTree(Override, true);
  EXPECT_EQ(resolveSignatureTree(Query), Override);
}

TEST_F(SignatureInstallTest, CliKeepsLegacySignaturesDirectories) {
  const auto Exe = Root / "bin";
  makeTree(Exe / "signatures");
  SignatureTreeQuery Query;
  Query.ExecutableDir = Exe;
  Query.LegacyCliPaths = true;
  EXPECT_EQ(resolveSignatureTree(Query), Exe / "signatures");
}

TEST_F(SignatureInstallTest, ParsesSha256Sums) {
  const std::string Sums =
      "aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa  "
      "neverd-1-signatures.tar.xz\n"
      "bbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbb *"
      "other.tar.xz\n";
  EXPECT_EQ(sha256FromSums(Sums, "neverd-1-signatures.tar.xz"),
            "aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa");
}

namespace {

constexpr const char *NightlyArchive =
    "neverd-3389.0.1-nightly.20261224-signatures.tar.xz";
constexpr const char *NightlyArchiveURL =
    "https://github.com/NeverSight/NeverD/releases/download/"
    "v3389.0.1-nightly.20261224/"
    "neverd-3389.0.1-nightly.20261224-signatures.tar.xz";
constexpr const char *NightlySumsURL =
    "https://github.com/NeverSight/NeverD/releases/download/"
    "v3389.0.1-nightly.20261224/SHA256SUMS";

std::string ReleasesJSON() {
  return R"JSON([
    {"draft": true, "prerelease": true, "assets": [
      {"name": "neverd-draft-signatures.tar.xz",
       "browser_download_url": "https://example.test/draft-signatures.tar.xz"},
      {"name": "SHA256SUMS",
       "browser_download_url": "https://example.test/draft-SHA256SUMS"}
    ]},
    {"draft": false, "prerelease": false, "assets": [
      {"name": "neverd-3389.0.1-linux-x86_64.tar.xz",
       "browser_download_url": "https://example.test/linux.tar.xz"}
    ]},
    {"draft": false, "prerelease": true, "assets": [
      {"name": "neverd-3389.0.1-nightly.20261224-signatures.tar.xz",
       "browser_download_url": "https://github.com/NeverSight/NeverD/releases/download/v3389.0.1-nightly.20261224/neverd-3389.0.1-nightly.20261224-signatures.tar.xz"},
      {"name": "SHA256SUMS",
       "browser_download_url": "https://github.com/NeverSight/NeverD/releases/download/v3389.0.1-nightly.20261224/SHA256SUMS"}
    ]},
    {"draft": false, "prerelease": false, "assets": [
      {"name": "neverd-3389.0.1-signatures.tar.xz",
       "browser_download_url": "https://example.test/older-signatures.tar.xz"},
      {"name": "SHA256SUMS",
       "browser_download_url": "https://example.test/older-SHA256SUMS"}
    ]}
  ])JSON";
}

} // namespace

TEST_F(SignatureInstallTest, ReleaseParserSkipsDraftsAndTakesNewestNightly) {
  const auto Source = signatureAssetsFromReleasesJSON(ReleasesJSON());
  EXPECT_EQ(Source.ArchiveName, NightlyArchive);
  EXPECT_EQ(Source.ArchiveURL, NightlyArchiveURL);
  EXPECT_EQ(Source.SumsURL, NightlySumsURL);
}

TEST_F(SignatureInstallTest, ReleaseParserSkipsReleasesWithoutSignatures) {
  const std::string JSON = R"JSON([
    {"draft": false, "assets": [
      {"name": "SHA256SUMS", "browser_download_url": "https://example.test/SHA256SUMS"}
    ]},
    {"draft": false, "prerelease": true, "assets": [
      {"name": "neverd-nightly-signatures.tar.xz",
       "browser_download_url": "https://example.test/nightly-signatures.tar.xz"}
    ]}
  ])JSON";
  const auto Source = signatureAssetsFromReleasesJSON(JSON);
  EXPECT_EQ(Source.ArchiveName, "neverd-nightly-signatures.tar.xz");
  EXPECT_EQ(Source.ArchiveURL,
            "https://example.test/nightly-signatures.tar.xz");
  EXPECT_TRUE(Source.SumsURL.empty());
}

TEST_F(SignatureInstallTest, ReleaseParserRejectsUnusableJSON) {
  EXPECT_TRUE(signatureAssetsFromReleasesJSON("{").ArchiveURL.empty());
  EXPECT_TRUE(signatureAssetsFromReleasesJSON("{\"message\":\"rate limited\"}")
                  .ArchiveURL.empty());
  EXPECT_TRUE(signatureAssetsFromReleasesJSON("[]").ArchiveURL.empty());
}

TEST_F(SignatureInstallTest, ResolvePrefersURLAndTagOverrides) {
  set("NEVERD_SIGNATURE_URL", "https://example.test/custom.tar.xz");
  auto Source = resolveSignatureDownload("3389.0.1", ReleasesJSON());
  EXPECT_EQ(Source.ArchiveURL, "https://example.test/custom.tar.xz");
  unset("NEVERD_SIGNATURE_URL");

  set("NEVERD_SIGNATURE_TAG", "v3389.0.1-nightly.20261224");
  Source = resolveSignatureDownload("3389.0.1", ReleasesJSON());
  EXPECT_EQ(Source.ArchiveName, NightlyArchive);
  EXPECT_EQ(Source.ArchiveURL,
            std::string("https://github.com/NeverSight/NeverD/releases/"
                        "download/v3389.0.1-nightly.20261224/") +
                NightlyArchive);
  unset("NEVERD_SIGNATURE_TAG");
}

TEST_F(SignatureInstallTest, ResolveUsesDiscoveredReleaseThenFallsBack) {
  EXPECT_TRUE(signatureDownloadNeedsReleaseQuery());
  auto Source = resolveSignatureDownload("3389.0.1", ReleasesJSON());
  EXPECT_EQ(Source.ArchiveName, NightlyArchive);
  EXPECT_EQ(Source.ArchiveURL, NightlyArchiveURL);
  EXPECT_EQ(Source.SumsURL, NightlySumsURL);

  Source = resolveSignatureDownload("3389.0.1", "");
  EXPECT_EQ(Source.ArchiveName, "neverd-3389.0.1-signatures.tar.xz");
  EXPECT_EQ(Source.ArchiveURL,
            "https://github.com/NeverSight/NeverD/releases/download/"
            "v3389.0.1/neverd-3389.0.1-signatures.tar.xz");
}

TEST_F(SignatureInstallTest, InstallsArchiveAtomically) {
  const auto Source = Root / "pack" / "signature";
  makeTree(Source);
  std::ofstream(Source / "pe" / "marker") << "ok";
  const auto Archive = Root / "neverd-test-signatures.tar.xz";
  const auto Command = std::string("tar -cJf \"") + Archive.string() +
                       "\" -C \"" + (Root / "pack").string() + "\" signature";
  ASSERT_EQ(std::system(Command.c_str()), 0);
  const auto Destination = Root / "installed" / "signature";
  std::string Error;
  ASSERT_TRUE(installSignatureArchive(Archive, Destination, Error)) << Error;
  EXPECT_TRUE(signatureTreeLooksValid(Destination));
  EXPECT_TRUE(std::filesystem::exists(Destination / "pe" / "marker"));
}

} // namespace
