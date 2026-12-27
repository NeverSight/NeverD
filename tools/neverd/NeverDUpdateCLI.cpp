//===- NeverDUpdateCLI.cpp - Check and apply NeverD updates from the CLI --===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//

#include "NeverDCLI.h"
#include "NeverDSymbolDownload.h"

#include "neverd/ReleaseIdentity.h"
#include "neverd/support/Checksum.h"
#include "neverd/support/FilePath.h"
#include "neverd/support/SHA256.h"
#include "neverd/update/Update.h"

#include "llvm/Support/Process.h"
#include "llvm/Support/WithColor.h"
#include "llvm/Support/raw_ostream.h"

#include <array>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

#ifdef _WIN32
#include <io.h>
#include <process.h>
#else
#include <fcntl.h>
#include <unistd.h>
#endif

namespace neverd::cli {
namespace {

namespace fs = std::filesystem;

constexpr long long UpdateArchiveMaxBytes = 8LL * 1024 * 1024 * 1024;
constexpr long UpdateArchiveTimeoutSeconds = 4 * 60 * 60;
constexpr long long UpdateMetadataMaxBytes = 32LL * 1024 * 1024;
constexpr long UpdateMetadataTimeoutSeconds = 60;

std::string readFile(const fs::path &Path) {
  std::ifstream In(Path, std::ios::binary);
  if (!In)
    return {};
  return std::string(std::istreambuf_iterator<char>(In),
                     std::istreambuf_iterator<char>());
}

std::string runCapture(const std::vector<std::string> &Command) {
  if (Command.empty())
    return {};
  std::string Line;
  for (const auto &Part : Command) {
    if (!Line.empty())
      Line.push_back(' ');
    Line += '\'';
    for (char Char : Part) {
      if (Char == '\'')
        Line += "'\\''";
      else
        Line.push_back(Char);
    }
    Line += '\'';
  }
#ifdef _WIN32
  FILE *Pipe = _popen(Line.c_str(), "r");
#else
  FILE *Pipe = popen(Line.c_str(), "r");
#endif
  if (!Pipe)
    return {};
  std::string Output;
  std::array<char, 512> Buffer{};
  while (fgets(Buffer.data(), static_cast<int>(Buffer.size()), Pipe))
    Output += Buffer.data();
#ifdef _WIN32
  _pclose(Pipe);
#else
  pclose(Pipe);
#endif
  return Output;
}

int runWait(const std::vector<std::string> &Command) {
  if (Command.empty())
    return 1;
#ifdef _WIN32
  std::string Line;
  for (const auto &Part : Command) {
    if (!Line.empty())
      Line.push_back(' ');
    Line += '"';
    Line += Part;
    Line += '"';
  }
  return std::system(Line.c_str());
#else
  std::string Line;
  for (const auto &Part : Command) {
    if (!Line.empty())
      Line.push_back(' ');
    Line += '\'';
    for (char Char : Part) {
      if (Char == '\'')
        Line += "'\\''";
      else
        Line.push_back(Char);
    }
    Line += '\'';
  }
  return std::system(Line.c_str());
#endif
}

bool headless() {
  if (const char *Flag = std::getenv("NEVERD_UPDATE_HEADLESS");
      Flag && *Flag && Flag[0] != '0')
    return true;
#ifdef _WIN32
  return !_isatty(_fileno(stdout));
#else
  return !isatty(STDOUT_FILENO);
#endif
}

bool interactiveTerminal() {
  using llvm::sys::Process;
  return !headless() && !std::getenv("CI") &&
         Process::FileDescriptorIsDisplayed(0) &&
         Process::StandardErrIsDisplayed();
}

std::string installedCliArchive() {
  std::string Name = std::string("neverd-") + ReleaseId + "-cli-";
#ifdef __APPLE__
  return Name + "macos-arm64.tar.xz";
#elif defined(_WIN32)
  return Name + (update::compiledHostArch() == update::HostArch::Arm64
                     ? "windows-arm64.zip"
                     : "windows-x64.zip");
#else
  return Name + (update::compiledHostArch() == update::HostArch::Arm64
                     ? "linux-arm64.tar.xz"
                     : "linux-x86_64.tar.xz");
#endif
}

bool fetchText(std::string_view Url, std::string &Body, std::string *Error) {
  const auto Cache = update::defaultUpdateCacheDirectory();
  if (Cache.empty()) {
    if (Error)
      *Error = "cannot resolve the user update directory";
    return false;
  }
  std::error_code EC;
  fs::create_directories(pathFromUTF8(Cache), EC);
  const auto File = pathFromUTF8(Cache) / "update-metadata.json";
  const std::vector<std::string> Headers = {
      "Accept: application/vnd.github+json"};
  const auto Result =
      fetchURL(std::string(Url), File, {}, UpdateMetadataMaxBytes,
               UpdateMetadataTimeoutSeconds, "NeverD-Update", Headers);
  if (Result.Status != 200) {
    if (Error)
      *Error = Result.Error.empty() ? "HTTP " + std::to_string(Result.Status)
                                    : Result.Error;
    return false;
  }
  Body = readFile(File);
  return !Body.empty();
}

void printCheck(const update::UpdateCheck &Check) {
  llvm::outs() << "Release ID: " << Check.Installed.ReleaseId << "\n"
               << "Install mode: " << update::installModeName(Check.Mode)
               << "\n"
               << "Channel: " << update::channelName(Check.Selected) << "\n";
  if (Check.Newer && Check.Available) {
    llvm::outs() << "Update available: yes\n"
                 << "Available: " << Check.Available->Version.ReleaseId << "\n";
  } else {
    llvm::outs() << "Update available: no\n";
  }
}

bool downloadAndVerify(const update::UpdateRelease &Release,
                       update::InstallMode Mode, std::string &PackagePath,
                       std::string &PackageDigest, std::string *Error) {
  const auto *Asset = update::assetForMode(Release, Mode);
  if (!Asset) {
    if (Error)
      *Error = "no matching archive for this install";
    return false;
  }
  const auto Cache = update::defaultUpdateCacheDirectory();
  if (Cache.empty()) {
    if (Error)
      *Error = "cannot resolve the user update directory";
    return false;
  }
  std::error_code EC;
  fs::create_directories(pathFromUTF8(Cache), EC);
  const auto Destination = pathFromUTF8(Cache) / Asset->Name;
  llvm::errs() << "Downloading " << Asset->Url << "\n";
  neverd::SHA256Stream ArchiveDigest;
  const auto Result = fetchURL(
      Asset->Url, Destination, {}, UpdateArchiveMaxBytes,
      UpdateArchiveTimeoutSeconds, "NeverD-Update", {}, &ArchiveDigest);
  if (Result.Status != 200) {
    if (Error)
      *Error = Result.Error.empty()
                   ? "download failed: HTTP " + std::to_string(Result.Status)
                   : Result.Error;
    return false;
  }

  std::string Sums;
  if (!support::isSha256Hex(Asset->Sha256)) {
    const auto *SumsAsset = update::sumsAsset(Release);
    if (!SumsAsset) {
      if (Error)
        *Error = "SHA256SUMS is missing";
      return false;
    }
    const auto SumsFile = pathFromUTF8(Cache) / "SHA256SUMS";
    const auto SumsResult =
        fetchURL(SumsAsset->Url, SumsFile, {}, UpdateMetadataMaxBytes,
                 UpdateMetadataTimeoutSeconds, "NeverD-Update");
    if (SumsResult.Status != 200) {
      if (Error)
        *Error = "could not download SHA256SUMS";
      return false;
    }
    Sums = readFile(SumsFile);
  }
  const auto Expected = update::expectedAssetDigest(*Asset, Sums);
  const auto Actual = support::sha256StreamHex(ArchiveDigest);
  if (!Expected || Actual.empty() ||
      support::lowerSha256Hex(Actual) != support::lowerSha256Hex(*Expected)) {
    fs::remove(Destination, EC);
    if (Error)
      *Error = "the downloaded file does not match SHA256SUMS";
    return false;
  }
  PackagePath = pathToUTF8(Destination);
  PackageDigest = support::lowerSha256Hex(Actual);
  return true;
}

#ifdef __APPLE__
bool verifyMacPackage(const std::string &PackagePath, std::string *Error) {
  const auto Signature =
      runCapture({"pkgutil", "--check-signature", PackagePath});
  if (!update::macPackageSignatureAccepted(Signature)) {
    if (Error)
      *Error = "the package signature could not be verified";
    return false;
  }
  if (runWait({"xcrun", "stapler", "validate", PackagePath}) != 0) {
    if (Error)
      *Error = "stapler validate failed";
    return false;
  }
  return true;
}
#endif

int applyDownloaded(update::InstallMode Mode, const std::string &PackagePath,
                    const std::string &PackageDigest,
                    const update::UpdateRelease &Release) {
  if (Mode == update::InstallMode::MacOSSignedPkg) {
#ifdef __APPLE__
    std::string Error;
    if (!verifyMacPackage(PackagePath, &Error)) {
      llvm::WithColor::error() << Error << "\n";
      return 1;
    }
    llvm::outs() << "Verified package: " << PackagePath << "\n";
    if (headless()) {
      llvm::outs() << "Open this package with Installer to finish:\n  "
                   << PackagePath << "\n";
      return 0;
    }
    if (runWait({"open", "-a", "Installer", PackagePath}) != 0) {
      llvm::outs() << "Open this package with Installer to finish:\n  "
                   << PackagePath << "\n";
    }
    return 0;
#else
    llvm::outs() << "Verified package: " << PackagePath << "\n";
    return 0;
#endif
  }

  if (update::installModeIsPortable(Mode)) {
    update::PortableApplyRequest Request;
    Request.Mode = Mode;
    Request.ArchivePath = PackagePath;
    Request.ArchiveSha256 = PackageDigest;
    Request.InstallRoot =
        update::portableInstallRoot(update::currentExecutablePath());
    Request.HelperDirectory = update::defaultUpdateCacheDirectory();
    Request.Relaunch = false;
    Request.ShowCliSkillHint =
        !UpdateYes && !UpdateApply && interactiveTerminal();
    Request.GuiPid =
#ifdef _WIN32
        static_cast<std::int64_t>(_getpid());
#else
        static_cast<std::int64_t>(getpid());
#endif
    std::string Error;
    if (Request.InstallRoot.empty() ||
        !update::portableApplyRequestIsSafe(Request, &Error)) {
      llvm::outs() << "Verified archive: " << PackagePath << "\n";
      if (!Release.HtmlUrl.empty())
        llvm::outs() << "Release page: " << Release.HtmlUrl << "\n";
      if (!Error.empty())
        llvm::outs() << Error << "\n";
      return 0;
    }
    const auto Helper = update::writePortableApplyHelper(Request, &Error);
    if (!Helper) {
      llvm::WithColor::error() << Error << "\n";
      return 1;
    }
    const auto Plan = update::planPortableApply(Request, &Error);
    if (!Plan) {
      llvm::WithColor::error() << Error << "\n";
      return 1;
    }
    llvm::outs() << "Verified archive: " << PackagePath << "\n"
                 << "Applying the portable update after this process exits.\n";
#ifdef _WIN32
    // Keep the terminal for an interactive handoff. A new console would
    // disappear with the helper, taking its final diagnostic with it.
    std::string Launch =
        Request.ShowCliSkillHint ? "start \"\" /b " : "start \"\" ";
    for (const auto &Part : Plan->LaunchCommand) {
      Launch += '"';
      Launch += Part;
      Launch += "\" ";
    }
    std::system(Launch.c_str());
#else
    std::vector<char *> Argv;
    auto Storage = Plan->LaunchCommand;
    for (auto &Part : Storage)
      Argv.push_back(Part.data());
    Argv.push_back(nullptr);
    const auto Child = fork();
    if (Child < 0) {
      llvm::WithColor::error() << "cannot start the portable update helper\n";
      return 1;
    }
    if (Child == 0) {
      // The helper waits for this CLI to be reaped. A caller collecting its
      // output can wait for EOF before reaping it. Keep terminal diagnostics
      // but release captured streams before starting that wait.
      const int Null = open("/dev/null", O_RDWR);
      if (Null < 0)
        _exit(127);
      for (int Fd : {STDIN_FILENO, STDOUT_FILENO, STDERR_FILENO})
        if (!isatty(Fd) && dup2(Null, Fd) < 0)
          _exit(127);
      if (Null > STDERR_FILENO)
        close(Null);
      execv(Argv[0], Argv.data());
      _exit(127);
    }
#endif
    return 0;
  }

  if (update::installModeIsSystemPackage(Mode)) {
    llvm::outs() << "Downloaded package: " << PackagePath << "\n"
                 << "Install with: "
                 << update::systemPackageInstallCommand(Mode, PackagePath)
                 << "\n";
    return 0;
  }

  const auto Url = Release.HtmlUrl.empty()
                       ? "https://github.com/NeverSight/NeverD/releases"
                       : Release.HtmlUrl;
  llvm::outs() << "Release page: " << Url << "\n";
  return 0;
}

} // namespace

void maybeShowUpdatedSkill() {
  if (!interactiveTerminal())
    return;

  // Old updaters leave the downloaded archive in the cache, but no receipt.
  // Don't infer an upgrade from a mere update check or a bundled SKILL.md.
  const auto Cache = update::defaultUpdateCacheDirectory();
  const auto Directory = pathFromUTF8(Cache);
  std::error_code EC;
  if (!Directory.is_absolute() ||
      !fs::is_regular_file(Directory / installedCliArchive(), EC))
    return;
  const auto Root =
      update::portableInstallRoot(update::currentExecutablePath());
  if (Root.empty())
    return;
  const auto Install = pathFromUTF8(Root);
  const auto Skill = Install / "bin" / "skills" / "neverd-cli" / "SKILL.md";
  if (fs::exists(Install / "CMakeCache.txt", EC) || EC ||
      !fs::is_regular_file(Skill, EC))
    return;

  // An atomic claim makes concurrent launches quiet after the first. A
  // read-only cache must not turn an optional hint into a command failure.
  const auto Receipt = pathFromUTF8(update::cliSkillHintReceipt(Cache, Root));
  if (fs::create_directory(Receipt, EC))
    llvm::errs() << "AI skill: " << pathToUTF8(Skill) << '\n';
}

int runUpdate(bool CheckOnly) {
  if (!UpdateChannel.empty() && UpdateChannel != "stable" &&
      UpdateChannel != "nightly") {
    llvm::WithColor::error() << "--channel must be stable or nightly\n";
    return 1;
  }
  const auto Channel = update::selectedChannel(UpdateChannel);
  const auto Mode = update::detectInstallMode();
  std::string Error;
  const auto Check = update::checkForUpdate(Channel, Mode, fetchText, &Error);
  if (!Check) {
    llvm::WithColor::error()
        << (Error.empty() ? "update check failed" : Error) << "\n";
    return 1;
  }
  printCheck(*Check);
  if (CheckOnly || !Check->Newer || !Check->Available)
    return 0;

  if (!update::installModeCanDownload(Mode)) {
    const auto Url = Check->Available->HtmlUrl.empty()
                         ? "https://github.com/NeverSight/NeverD/releases"
                         : Check->Available->HtmlUrl;
    llvm::outs() << "Release page: " << Url << "\n";
    return 0;
  }

  std::string PackagePath;
  std::string PackageDigest;
  if (!downloadAndVerify(*Check->Available, Mode, PackagePath, PackageDigest,
                         &Error)) {
    if (Error == "no matching archive for this install") {
      const auto Url = Check->Available->HtmlUrl.empty()
                           ? "https://github.com/NeverSight/NeverD/releases"
                           : Check->Available->HtmlUrl;
      llvm::outs() << "Release page: " << Url << "\n";
      return 0;
    }
    llvm::WithColor::error() << Error << "\n";
    return 1;
  }
  llvm::outs() << "Verified download: " << PackagePath << "\n";
  return applyDownloaded(Mode, PackagePath, PackageDigest, *Check->Available);
}

} // namespace neverd::cli
