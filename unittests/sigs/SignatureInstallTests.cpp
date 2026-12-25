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
           ("neverd-signature-install-" + std::to_string(reinterpret_cast<uintptr_t>(this)));
    std::filesystem::remove_all(Root);
    std::filesystem::create_directories(Root);
    SavedHome = take("HOME");
    SavedOverride = take("NEVERD_SIGNATURE_DIR");
    SavedXdg = take("XDG_DATA_HOME");
    set("HOME", (Root / "home").string());
    unset("NEVERD_SIGNATURE_DIR");
    unset("XDG_DATA_HOME");
    std::filesystem::create_directories(Root / "home");
  }

  void TearDown() override {
    restore("HOME", SavedHome);
    restore("NEVERD_SIGNATURE_DIR", SavedOverride);
    restore("XDG_DATA_HOME", SavedXdg);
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
  std::string SavedHome, SavedOverride, SavedXdg;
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
