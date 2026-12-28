//===- NeverDSkillHint.cpp - Where an update put the AI skill -------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//

#include "NeverDSkillHint.h"

#include "neverd/ReleaseIdentity.h"
#include "neverd/support/FilePath.h"
#include "neverd/update/Update.h"

#include "llvm/Support/Process.h"
#include "llvm/Support/raw_ostream.h"

#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <string>

#ifdef _WIN32
#include <io.h>
#else
#include <unistd.h>
#endif

namespace fs = std::filesystem;

namespace neverd::cli {
namespace {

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

} // namespace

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

} // namespace neverd::cli
