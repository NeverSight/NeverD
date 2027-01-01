//===- InstallMode.cpp - Detect how this NeverD copy was installed --------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//

#include "neverd/ReleaseIdentity.h"
#include "neverd/support/FilePath.h"
#include "neverd/update/Update.h"

#include <array>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <mutex>
#include <optional>
#include <string>

#ifdef _WIN32
#include <windows.h>
#elif defined(__APPLE__)
#include <limits.h>
#include <mach-o/dyld.h>
#else
#include <unistd.h>
#endif

namespace neverd::update {
namespace {

namespace fs = std::filesystem;

bool defaultExists(std::string_view Path) {
  std::error_code Error;
  return fs::exists(pathFromUTF8(Path), Error);
}

std::string defaultRun(const std::vector<std::string> &Command) {
  if (Command.empty())
    return {};
  std::string Line;
#ifndef _WIN32
  // The answers are read as words, which these tools translate.
  Line = "LC_ALL=C";
#endif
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

std::string currentExecutable() {
#ifdef _WIN32
  std::wstring Path(MAX_PATH, L'\0');
  const DWORD Size = GetModuleFileNameW(nullptr, Path.data(), MAX_PATH);
  if (!Size || Size == MAX_PATH)
    return {};
  Path.resize(Size);
  return pathToUTF8(Path);
#elif defined(__APPLE__)
  char Buffer[PATH_MAX];
  uint32_t Size = sizeof(Buffer);
  if (_NSGetExecutablePath(Buffer, &Size) == 0)
    return fs::weakly_canonical(Buffer).string();
  return {};
#else
  std::error_code Error;
  auto Path = fs::read_symlink("/proc/self/exe", Error);
  if (!Error)
    return Path.string();
  return {};
#endif
}

bool contains(std::string_view Haystack, std::string_view Needle) {
  return Haystack.find(Needle) != std::string_view::npos;
}

std::string macBundleFrom(std::string_view Executable) {
  for (const char *Marker : {"/NeverD.app/", "/NeverD Harness.app/"}) {
    const auto At = Executable.find(Marker);
    if (At != std::string_view::npos)
      return std::string(Executable.substr(0, At + std::strlen(Marker) - 1));
  }
  return {};
}

std::string signedMacBundle(std::string_view Bundle) {
  if (Bundle.size() >= 10 &&
      Bundle.compare(Bundle.size() - 10, 10, "NeverD.app") == 0)
    return std::string(Bundle);
  const auto Slash = Bundle.rfind('/');
  if (Slash == std::string_view::npos)
    return {};
  return std::string(Bundle.substr(0, Slash + 1)) + "NeverD.app";
}

std::string siblingPath(std::string_view Executable, std::string_view Name) {
  const fs::path Exe = pathFromUTF8(Executable);
  if (Exe.empty())
    return {};
  return pathToUTF8(Exe.parent_path() / pathFromUTF8(Name));
}

bool hasDesktopGui(const InstallProbe &Probe, std::string_view Executable) {
  const auto Exists = Probe.Exists ? Probe.Exists : defaultExists;
  if (!Probe.BundlePath.empty() || !macBundleFrom(Executable).empty())
    return true;
#ifdef _WIN32
  if (Exists(siblingPath(Executable, "neverd-gui.exe")))
    return true;
#else
  if (Exists(siblingPath(Executable, "neverd-gui")))
    return true;
#endif
#ifdef __APPLE__
  const fs::path Exe = pathFromUTF8(Executable);
  if (Exe.parent_path().filename() == "bin" &&
      Exists(pathToUTF8(Exe.parent_path().parent_path() / "NeverD.app")))
    return true;
#endif
  return false;
}

} // namespace

std::string_view installModeName(InstallMode Mode) {
  switch (Mode) {
  case InstallMode::MacOSSignedPkg:
    return "MacOSSignedPkg";
  case InstallMode::MacOSPortableTar:
    return "MacOSPortableTar";
  case InstallMode::MacOSCliTar:
    return "MacOSCliTar";
  case InstallMode::WindowsPortableZip:
    return "WindowsPortableZip";
  case InstallMode::WindowsCliZip:
    return "WindowsCliZip";
  case InstallMode::WindowsInstaller:
    return "WindowsInstaller";
  case InstallMode::LinuxPortableTar:
    return "LinuxPortableTar";
  case InstallMode::LinuxCliTar:
    return "LinuxCliTar";
  case InstallMode::LinuxDeb:
    return "LinuxDeb";
  case InstallMode::LinuxArch:
    return "LinuxArch";
  case InstallMode::Unknown:
    break;
  }
  return "Unknown";
}

bool installModeCanApply(InstallMode Mode) {
  return Mode == InstallMode::MacOSSignedPkg ||
         installModeUsesUpdateHelper(Mode);
}

bool installModeUsesUpdateHelper(InstallMode Mode) {
  return Mode == InstallMode::WindowsInstaller || installModeIsPortable(Mode);
}

bool installModeCanDownload(InstallMode Mode) {
  return Mode != InstallMode::Unknown;
}

bool installModeIsSystemPackage(InstallMode Mode) {
  return Mode == InstallMode::LinuxDeb || Mode == InstallMode::LinuxArch;
}

bool installModeIsCli(InstallMode Mode) {
  return Mode == InstallMode::MacOSCliTar ||
         Mode == InstallMode::WindowsCliZip || Mode == InstallMode::LinuxCliTar;
}

bool installModeIsPortable(InstallMode Mode) {
  return Mode == InstallMode::MacOSPortableTar ||
         Mode == InstallMode::WindowsPortableZip ||
         Mode == InstallMode::LinuxPortableTar || installModeIsCli(Mode);
}

std::string_view macTeamId() { return neverd::MacTeamId; }

bool macPackageSignatureAccepted(std::string_view CheckSignatureOutput,
                                 std::string_view TeamId) {
  if (!contains(CheckSignatureOutput, "Developer ID Installer"))
    return false;
  if (TeamId.empty())
    return true;
  return contains(CheckSignatureOutput, TeamId);
}

InstallProbe currentInstallProbe() {
  InstallProbe Probe;
  Probe.Exists = defaultExists;
  Probe.Run = defaultRun;
  Probe.ExecutablePath = currentExecutable();
  Probe.BundlePath = macBundleFrom(Probe.ExecutablePath);
  return Probe;
}

InstallMode detectWindowsInstallMode(const InstallProbe &Probe) {
  const auto Exists = Probe.Exists ? Probe.Exists : defaultExists;
  std::string Exe = Probe.ExecutablePath;
  if (Exe.empty())
    return InstallMode::Unknown;
  for (char &Char : Exe)
    if (Char == '\\')
      Char = '/';
  const auto Slash = Exe.rfind('/');
  if (Slash == std::string::npos)
    return InstallMode::WindowsCliZip;
  const std::string Dir = Exe.substr(0, Slash);
  if (Probe.BundlePath.empty() && !Exists(Dir + "/neverd-gui.exe"))
    return InstallMode::WindowsCliZip;
  const auto ParentSlash = Dir.rfind('/');
  if (ParentSlash != std::string::npos) {
    std::string Leaf = Dir.substr(ParentSlash + 1);
    for (char &Char : Leaf)
      if (Char >= 'A' && Char <= 'Z')
        Char = static_cast<char>(Char - 'A' + 'a');
    if (Leaf == "bin") {
      const std::string Root = Dir.substr(0, ParentSlash);
      // The marker belongs to this copy only. A portable ZIP remains portable
      // even when another copy of NeverD is installed on the same computer.
      if (Exists(Root + "/neverd-installer.ini") ||
          (Exists(Root + "/Uninstall.exe") &&
           Exists(Root + "/neverd-installed-files.txt")))
        return InstallMode::WindowsInstaller;
    }
  }
  return InstallMode::WindowsPortableZip;
}

InstallMode detectInstallMode(const InstallProbe &Probe) {
  const auto Exists = Probe.Exists ? Probe.Exists : defaultExists;
  const auto Run = Probe.Run ? Probe.Run : defaultRun;
  const auto &Exe = Probe.ExecutablePath;

#ifdef __APPLE__
  std::string Bundle = Probe.BundlePath;
  if (Bundle.empty())
    Bundle = macBundleFrom(Exe);
  const auto Product = signedMacBundle(Bundle);
  if (Product == "/Applications/NeverD.app" ||
      Product.ends_with("/Applications/NeverD.app")) {
    const auto Signature = Run({"codesign", "-dv", "--verbose=4", Product});
    const auto Receipts = Run({"pkgutil", "--pkgs"});
    const bool DeveloperId = contains(Signature, "Developer ID Application") ||
                             contains(Signature, "Developer ID Installer");
    const bool Receipt = contains(Receipts, "neverd") ||
                         contains(Receipts, "NeverD") ||
                         contains(Receipts, "dev.neversight.neverd");
    if (DeveloperId || Receipt)
      return InstallMode::MacOSSignedPkg;
  }
  if (!Bundle.empty() || hasDesktopGui(Probe, Exe))
    return InstallMode::MacOSPortableTar;
  if (Exists(Exe) || !Exe.empty())
    return InstallMode::MacOSCliTar;
  return InstallMode::Unknown;
#elif defined(_WIN32)
  (void)Exists;
  (void)Run;
  return detectWindowsInstallMode(Probe);
#else
  if (!Exe.empty()) {
    const auto Deb = Run({"dpkg", "-S", Exe});
    if (!Deb.empty() && Deb.find("no path found") == std::string::npos &&
        Deb.find("dpkg-query:") == std::string::npos)
      return InstallMode::LinuxDeb;
    const auto Arch = Run({"pacman", "-Qo", Exe});
    if (contains(Arch, " is owned by "))
      return InstallMode::LinuxArch;
    if (hasDesktopGui(Probe, Exe))
      return InstallMode::LinuxPortableTar;
    return InstallMode::LinuxCliTar;
  }
  return InstallMode::Unknown;
#endif
}

InstallMode detectInstallMode() {
  static std::mutex Mutex;
  static std::optional<InstallMode> Cached;
  std::lock_guard<std::mutex> Lock(Mutex);
  if (!Cached)
    Cached = detectInstallMode(currentInstallProbe());
  return *Cached;
}

std::string currentExecutablePath() { return currentExecutable(); }

} // namespace neverd::update
