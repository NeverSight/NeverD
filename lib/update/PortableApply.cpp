//===- PortableApply.cpp - Portable archive apply and helper scripts ------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//

#include "neverd/support/Checksum.h"
#include "neverd/support/FilePath.h"
#include "neverd/update/Update.h"

#include <algorithm>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <vector>

#ifdef _WIN32
#include <windows.h>
#else
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>
#endif

namespace neverd::update {
namespace {

namespace fs = std::filesystem;

void setError(std::string *Error, std::string Message) {
  if (Error)
    *Error = std::move(Message);
}

std::string shellQuote(std::string_view Text) {
  std::string Out = "'";
  for (char Char : Text) {
    if (Char == '\'')
      Out += "'\\''";
    else
      Out.push_back(Char);
  }
  Out.push_back('\'');
  return Out;
}

std::string powershellQuote(std::string_view Text) {
  std::string Out = "'";
  for (char Char : Text) {
    if (Char == '\'')
      Out += "''";
    else
      Out.push_back(Char);
  }
  Out.push_back('\'');
  return Out;
}

bool hasDotDot(const fs::path &Path) {
  for (const auto &Part : Path) {
    if (Part == "..")
      return true;
  }
  return false;
}

bool isForbiddenRoot(const fs::path &Path) {
  const auto Text = pathToUTF8(Path);
  if (Text.empty() || Text == "/" || Text == "\\")
    return true;
#ifdef _WIN32
  if (Text.size() == 2 && Text[1] == ':')
    return true;
  if (Text.size() == 3 && Text[1] == ':' && (Text[2] == '\\' || Text[2] == '/'))
    return true;
#endif
  static constexpr const char *Forbidden[] = {
      "/usr",  "/usr/bin", "/opt", "/opt/neverd", "/Applications", "/bin",
      "/sbin", "/etc",     "/var", "/System",     "/Library"};
  for (const char *Item : Forbidden) {
    if (Text == Item)
      return true;
  }
  if (const char *Home = std::getenv("HOME"); Home && Text == Home)
    return true;
#ifdef _WIN32
  if (const char *Home = std::getenv("USERPROFILE"); Home && Text == Home)
    return true;
#endif
  return false;
}

bool pathInside(const fs::path &Inner, const fs::path &Outer) {
  std::error_code Error;
  const auto CanonicalInner = fs::weakly_canonical(Inner, Error);
  if (Error)
    return false;
  const auto CanonicalOuter = fs::weakly_canonical(Outer, Error);
  if (Error)
    return false;
  const auto InnerText = pathToUTF8(CanonicalInner);
  const auto OuterText = pathToUTF8(CanonicalOuter);
  if (InnerText == OuterText)
    return true;
  const auto Prefix =
      OuterText.back() == '/' || OuterText.back() == '\\'
          ? OuterText
          : OuterText + static_cast<char>(fs::path::preferred_separator);
  return InnerText.rfind(Prefix, 0) == 0;
}

int runCommand(const std::vector<std::string> &Command) {
  if (Command.empty())
    return 1;
#ifdef _WIN32
  std::string Line;
  for (const auto &Part : Command) {
    if (!Line.empty())
      Line.push_back(' ');
    Line += '"';
    for (char Char : Part) {
      if (Char == '"')
        Line += "\\\"";
      else
        Line.push_back(Char);
    }
    Line += '"';
  }
  return std::system(Line.c_str());
#else
  std::string Line;
  for (const auto &Part : Command) {
    if (!Line.empty())
      Line.push_back(' ');
    Line += shellQuote(Part);
  }
  const int Status = std::system(Line.c_str());
  if (Status == -1)
    return 1;
  if (WIFEXITED(Status))
    return WEXITSTATUS(Status);
  return 1;
#endif
}

void preserveCliUserData(const fs::path &InstallRoot, const fs::path &Payload) {
  std::error_code Error;
  if (!fs::is_directory(InstallRoot, Error) ||
      !fs::is_directory(Payload, Error))
    return;
  for (const auto &Entry : fs::directory_iterator(InstallRoot, Error)) {
    const auto Name = Entry.path().filename();
    if (fs::exists(Payload / Name, Error))
      continue;
    fs::copy(Entry.path(), Payload / Name,
             fs::copy_options::recursive | fs::copy_options::copy_symlinks,
             Error);
  }
}

std::string unixHelperScript(const PortableApplyRequest &Request,
                             const PortableApplyPlan &Plan) {
  std::ostringstream Out;
  Out << "#!/bin/sh\n"
      << "set -eu\n"
      << "GUI_PID=" << Request.GuiPid << "\n"
      << "WORKER_PID=" << Request.WorkerPid << "\n"
      << "ARCHIVE=" << shellQuote(Request.ArchivePath) << "\n"
      << "INSTALL_ROOT=" << shellQuote(Request.InstallRoot) << "\n"
      << "STAGING=" << shellQuote(Plan.StagingDirectory) << "\n"
      << "BACKUP=" << shellQuote(Plan.BackupDirectory) << "\n"
      << "RELAUNCH=" << shellQuote(Request.RelaunchPath) << "\n"
      << "EXPECTED=" << shellQuote(Request.ArchiveSha256) << "\n"
      << "HELPER_DIR=" << shellQuote(Request.HelperDirectory) << "\n"
      << "PRESERVE_USER_DATA=" << (installModeIsCli(Request.Mode) ? 1 : 0)
      << "\n"
      << "case \"$INSTALL_ROOT\" in\n"
      << "  ''|/|/usr|/usr/*|/opt|/opt/neverd|/Applications|/bin|/sbin|/etc) "
         "echo 'unsafe install root' >&2; exit 1 ;;\n"
      << "esac\n"
      << "case \"$ARCHIVE\" in *..*) echo 'unsafe archive path' >&2; exit 1 ;; "
         "esac\n"
      << "case \"$HELPER_DIR\" in \"$INSTALL_ROOT\"|\"$INSTALL_ROOT\"/*) "
         "echo 'helper must stay outside the install root' >&2; exit 1 ;; "
         "esac\n"
      << "wait_pid() {\n"
      << "  pid=\"$1\"\n"
      << "  [ -z \"$pid\" ] || [ \"$pid\" = 0 ] && return 0\n"
      << "  while kill -0 \"$pid\" 2>/dev/null; do sleep 0.2; done\n"
      << "}\n"
      << "wait_pid \"$GUI_PID\"\n"
      << "wait_pid \"$WORKER_PID\"\n"
      << "if command -v shasum >/dev/null 2>&1; then\n"
      << "  ACTUAL=$(shasum -a 256 \"$ARCHIVE\" | awk '{print $1}')\n"
      << "elif command -v sha256sum >/dev/null 2>&1; then\n"
      << "  ACTUAL=$(sha256sum \"$ARCHIVE\" | awk '{print $1}')\n"
      << "else\n"
      << "  echo 'no SHA-256 tool' >&2; exit 1\n"
      << "fi\n"
      << "if [ \"$ACTUAL\" != \"$EXPECTED\" ]; then\n"
      << "  echo 'archive digest mismatch' >&2; exit 1\n"
      << "fi\n"
      << "rm -rf \"$STAGING\"\n"
      << "mkdir -p \"$STAGING\"\n"
      << "case \"$ARCHIVE\" in\n"
      << "  *.zip) unzip -q \"$ARCHIVE\" -d \"$STAGING\" ;;\n"
      << "  *.tar.xz|*.txz) tar -xJf \"$ARCHIVE\" -C \"$STAGING\" ;;\n"
      << "  *) echo 'unsupported archive' >&2; exit 1 ;;\n"
      << "esac\n"
      << "PAYLOAD=\"$STAGING\"\n"
      << "if [ ! -e \"$STAGING/bin\" ] && [ ! -d \"$STAGING/NeverD.app\" ]; "
         "then\n"
      << "  set -- \"$STAGING\"/*\n"
      << "  if [ \"$#\" -eq 1 ] && [ -d \"$1\" ]; then PAYLOAD=\"$1\"; fi\n"
      << "fi\n"
      << "if [ \"$PRESERVE_USER_DATA\" = 1 ] && [ -d \"$INSTALL_ROOT\" ]; "
         "then\n"
      << "  for Entry in \"$INSTALL_ROOT\"/* \"$INSTALL_ROOT\"/.[!.]* "
         "\"$INSTALL_ROOT\"/..?*; do\n"
      << "    [ -e \"$Entry\" ] || continue\n"
      << "    Name=$(basename \"$Entry\")\n"
      << "    if [ ! -e \"$PAYLOAD/$Name\" ]; then\n"
      << "      cp -R \"$Entry\" \"$PAYLOAD/$Name\"\n"
      << "    fi\n"
      << "  done\n"
      << "fi\n"
      << "rm -rf \"$BACKUP\"\n"
      << "mv \"$INSTALL_ROOT\" \"$BACKUP\"\n"
      << "if ! mv \"$PAYLOAD\" \"$INSTALL_ROOT\"; then\n"
      << "  mv \"$BACKUP\" \"$INSTALL_ROOT\"\n"
      << "  echo 'portable swap failed; restored the previous install' >&2\n"
      << "  exit 1\n"
      << "fi\n";
  if (Request.ShowCliSkillHint) {
    const auto Receipt =
        cliSkillHintReceipt(Request.HelperDirectory, Request.InstallRoot);
    Out << "SKILL=\"$INSTALL_ROOT/bin/skills/neverd-cli/SKILL.md\"\n"
        << "if [ -t 2 ] && [ -f \"$SKILL\" ]; then\n"
        << "  mkdir " << shellQuote(Receipt) << " 2>/dev/null || :\n"
        << "  printf 'AI skill: %s\\n' \"$SKILL\" >&2 || :\n"
        << "fi\n";
  }
  Out << "if [ -n \"$RELAUNCH\" ]; then\n"
      << "  if [ -d \"$RELAUNCH\" ]; then\n"
      << "    open \"$RELAUNCH\"\n"
      << "  else\n"
      << "    \"$RELAUNCH\" >/dev/null 2>&1 &\n"
      << "  fi\n"
      << "fi\n"
      << "rm -rf \"$BACKUP\" \"$STAGING\"\n"
      << "rm -f \"$0\"\n";
  return Out.str();
}

#ifdef _WIN32
std::string windowsHelperScript(const PortableApplyRequest &Request,
                                const PortableApplyPlan &Plan) {
  std::ostringstream Out;
  Out << "$ErrorActionPreference = 'Stop'\n"
      << "$GuiPid = " << Request.GuiPid << "\n"
      << "$WorkerPid = " << Request.WorkerPid << "\n"
      << "$Archive = " << powershellQuote(Request.ArchivePath) << "\n"
      << "$InstallRoot = " << powershellQuote(Request.InstallRoot) << "\n"
      << "$Staging = " << powershellQuote(Plan.StagingDirectory) << "\n"
      << "$Backup = " << powershellQuote(Plan.BackupDirectory) << "\n"
      << "$Relaunch = " << powershellQuote(Request.RelaunchPath) << "\n"
      << "$Expected = " << powershellQuote(Request.ArchiveSha256) << "\n"
      << "$HelperDir = " << powershellQuote(Request.HelperDirectory) << "\n"
      << "$PreserveUserData = " << (installModeIsCli(Request.Mode) ? 1 : 0)
      << "\n"
      << "if ([string]::IsNullOrWhiteSpace($InstallRoot) -or $InstallRoot "
         "-match "
         "'\\.\\.') { throw 'unsafe install root' }\n"
      << "if ($HelperDir.StartsWith($InstallRoot, "
         "[System.StringComparison]::OrdinalIgnoreCase)) { throw 'helper must "
         "stay outside the install root' }\n"
      << "if ($GuiPid -gt 0) { Wait-Process -Id $GuiPid "
         "-ErrorAction SilentlyContinue }\n"
      << "if ($WorkerPid -gt 0) { Wait-Process -Id $WorkerPid "
         "-ErrorAction SilentlyContinue }\n"
      << "Get-Process -Name 'neverd-worker' -ErrorAction SilentlyContinue | "
         "Wait-Process -ErrorAction SilentlyContinue\n"
      << "$Actual = (Get-FileHash -Algorithm SHA256 -LiteralPath "
         "$Archive).Hash."
         "ToLowerInvariant()\n"
      << "if ($Actual -ne $Expected.ToLowerInvariant()) { throw 'archive "
         "digest "
         "mismatch' }\n"
      << "if (Test-Path -LiteralPath $Staging) { Remove-Item -Recurse -Force "
         "-LiteralPath $Staging }\n"
      // As in install.ps1, keep the destination literal. Expand-Archive
      // interprets square brackets in -DestinationPath as wildcards.
      << "Add-Type -AssemblyName System.IO.Compression.FileSystem\n"
      << "[IO.Compression.ZipFile]::ExtractToDirectory($Archive, $Staging)\n"
      << "$Payload = $Staging\n"
      << "if (-not (Test-Path -LiteralPath (Join-Path $Staging 'bin'))) {\n"
      << "  $Children = @(Get-ChildItem -LiteralPath $Staging)\n"
      << "  if ($Children.Count -eq 1 -and $Children[0].PSIsContainer) { "
         "$Payload = $Children[0].FullName }\n"
      << "}\n"
      << "if ($PreserveUserData -eq 1 -and (Test-Path -LiteralPath "
         "$InstallRoot)) {\n"
      << "  Get-ChildItem -LiteralPath $InstallRoot -Force | ForEach-Object {\n"
      << "    $Dest = Join-Path $Payload $_.Name\n"
      << "    if (-not (Test-Path -LiteralPath $Dest)) {\n"
      << "      Copy-Item -LiteralPath $_.FullName -Destination $Dest "
         "-Recurse -Force\n"
      << "    }\n"
      << "  }\n"
      << "}\n"
      << "if (Test-Path -LiteralPath $Backup) { Remove-Item -Recurse -Force "
         "-LiteralPath $Backup }\n"
      << "Rename-Item -LiteralPath $InstallRoot -NewName (Split-Path $Backup "
         "-Leaf)\n"
      << "try {\n"
      // The payload may be nested in staging. Move it directly: renaming
      // first invalidates the source path for the subsequent move.
      << "  [IO.Directory]::Move($Payload, $InstallRoot)\n"
      << "} catch {\n"
      << "  if (Test-Path -LiteralPath $InstallRoot) { Remove-Item -Recurse "
         "-Force -LiteralPath $InstallRoot }\n"
      << "  Rename-Item -LiteralPath $Backup -NewName (Split-Path $InstallRoot "
         "-Leaf)\n"
      << "  throw\n"
      << "}\n";
  if (Request.ShowCliSkillHint) {
    const auto Receipt =
        cliSkillHintReceipt(Request.HelperDirectory, Request.InstallRoot);
    Out << "$Skill = Join-Path $InstallRoot 'bin/skills/neverd-cli/SKILL.md'\n"
        << "if (-not [Console]::IsErrorRedirected -and "
           "[IO.File]::Exists($Skill)) {\n"
        << "  try { [void][IO.Directory]::CreateDirectory("
        << powershellQuote(Receipt) << ") } catch {}\n"
        << "  [Console]::Error.WriteLine(\"AI skill: $Skill\")\n"
        << "}\n";
  }
  Out << "if (-not [string]::IsNullOrWhiteSpace($Relaunch)) { "
         "Start-Process -FilePath $Relaunch }\n"
      << "if (Test-Path -LiteralPath $Backup) { Remove-Item -Recurse -Force "
         "-LiteralPath $Backup }\n"
      << "if (Test-Path -LiteralPath $Staging) { Remove-Item -Recurse -Force "
         "-LiteralPath $Staging }\n";
  return Out.str();
}
#endif

} // namespace

std::string defaultUpdateCacheDirectory() {
  if (const auto Override = support::envOr("NEVERD_UPDATE_CACHE_DIR", {});
      !Override.empty())
    return Override;
  const auto Root = support::userNeverDDataDirectory();
  if (Root.empty())
    return {};
  return pathToUTF8(Root / "updates");
}

std::string cliSkillHintReceipt(std::string_view Cache,
                                std::string_view InstallRoot) {
  return pathToUTF8(pathFromUTF8(Cache) /
                    ("cli-skill-shown-" + support::sha256Hex(InstallRoot)));
}

std::string portableInstallRoot(std::string_view ExecutablePath,
                                std::string_view BundlePath) {
  fs::path Exe = neverd::pathFromUTF8(ExecutablePath);
#ifdef __APPLE__
  fs::path Bundle = pathFromUTF8(BundlePath);
  if (Bundle.empty()) {
    const auto Marker = std::string("/NeverD.app/");
    const auto Text = std::string(ExecutablePath);
    const auto At = Text.find(Marker);
    if (At != std::string::npos)
      Bundle = pathFromUTF8(Text.substr(0, At + Marker.size() - 1));
  }
  if (!Bundle.empty()) {
    const auto Parent = Bundle.parent_path();
    std::error_code Error;
    if (fs::exists(Parent / "bin", Error) ||
        fs::exists(Parent / "NeverD Harness.app", Error))
      return pathToUTF8(Parent);
    return pathToUTF8(Bundle);
  }
#endif
  const auto Name = Exe.filename();
  if (Name == "neverd-gui" || Name == "neverd-gui.exe" || Name == "NeverD" ||
      Name == "neverd" || Name == "neverd.exe" || Name == "neverd-cli" ||
      Name == "neverd-harness" || Name == "neverd-harness.exe" ||
      Name == "neverd-harness-gui" || Name == "neverd-harness-gui.exe" ||
      Name == "NeverD Harness") {
    if (Exe.parent_path().filename() == "bin")
      return pathToUTF8(Exe.parent_path().parent_path());
    if (Exe.parent_path().filename() == "MacOS")
      return pathToUTF8(Exe.parent_path().parent_path().parent_path());
  }
  if (!Exe.empty())
    return pathToUTF8(Exe.parent_path());
  return {};
}

std::string systemPackageInstallCommand(InstallMode Mode,
                                        std::string_view PackagePath) {
  const auto Quoted = shellQuote(PackagePath);
  if (Mode == InstallMode::LinuxDeb)
    return "sudo apt install " + Quoted;
  if (Mode == InstallMode::LinuxArch)
    return "sudo pacman -U " + Quoted;
  return {};
}

bool updatePathIsSafe(std::string_view Path, std::string *Error) {
  if (Path.empty()) {
    setError(Error, "path is empty");
    return false;
  }
  const fs::path Parsed = pathFromUTF8(Path);
  if (!Parsed.is_absolute()) {
    setError(Error, "path must be absolute");
    return false;
  }
  if (hasDotDot(Parsed)) {
    setError(Error, "path must not contain '..'");
    return false;
  }
  return true;
}

/// Windows NSIS upgrade.
std::optional<std::string>
windowsInstallerArguments(const PortableApplyRequest &Request,
                          WindowsInstallScope Scope, std::string *Error) {
  auto normalize = [](std::string Text) {
    std::replace(Text.begin(), Text.end(), '/', '\\');
    return Text;
  };
  auto lower = [](std::string Text) {
    for (char &Char : Text)
      if (Char >= 'A' && Char <= 'Z')
        Char = static_cast<char>(Char - 'A' + 'a');
    return Text;
  };
  const auto Archive = normalize(Request.ArchivePath);
  const auto Slash = Archive.rfind('\\');
  const auto Name =
      lower(Slash == std::string::npos ? Archive : Archive.substr(Slash + 1));
  constexpr std::string_view Suffix = "-setup.exe";
  if (Name.size() < Suffix.size() ||
      Name.compare(Name.size() - Suffix.size(), Suffix.size(), Suffix) != 0) {
    setError(Error, "the update package is not a NeverD Windows installer");
    return std::nullopt;
  }

  std::string Dir = normalize(Request.InstallRoot);
  for (unsigned char Char : Dir) {
    if (Char < 32 || Char == '"' || Char == '<' || Char == '>' || Char == '|' ||
        Char == '*' || Char == '?') {
      setError(Error,
               "invalid characters in the Windows installation directory");
      return std::nullopt;
    }
  }
  while (Dir.size() > 3 && Dir.back() == '\\')
    Dir.pop_back();
  if (Dir.empty() || Dir.size() > 900) {
    setError(Error, "invalid Windows installation directory");
    return std::nullopt;
  }

  std::string Args = "/S ";
  Args += Scope == WindowsInstallScope::Machine ? "/AllUsers" : "/CurrentUser";
  Args += " /AutoUpdate";
  if (Request.Relaunch) {
    const auto Target = lower(normalize(Request.RelaunchPath));
    if (Target == lower(Dir + "\\bin\\neverd-gui.exe"))
      Args += " /RelaunchGUI";
    else if (Target == lower(Dir + "\\bin\\neverd-harness-gui.exe"))
      Args += " /RelaunchHarness";
    else {
      setError(Error,
               "invalid application to relaunch after the Windows update");
      return std::nullopt;
    }
  }
  // NSIS requires /D to be the final argument and does not accept quotes.
  Args += " /D=" + Dir;
  return Args;
}
std::optional<std::string>
windowsInstallerUpdateScript(const PortableApplyRequest &Request,
                             std::string *Error) {
  if (Request.Mode != InstallMode::WindowsInstaller) {
    setError(Error, "install mode is not the Windows installer");
    return std::nullopt;
  }
  if (!portableApplyRequestIsSafe(Request, Error))
    return std::nullopt;
  const auto Machine =
      windowsInstallerArguments(Request, WindowsInstallScope::Machine, Error);
  const auto User =
      windowsInstallerArguments(Request, WindowsInstallScope::User, Error);
  if (!Machine || !User)
    return std::nullopt;

  auto quote = [](std::string_view Text) {
    std::string Out = powershellQuote(Text);
    for (const char *Quote :
         {"\xE2\x80\x98", "\xE2\x80\x99", "\xE2\x80\x9A", "\xE2\x80\x9B"}) {
      std::size_t At = 0;
      while ((At = Out.find(Quote, At)) != std::string::npos) {
        Out.insert(At, Quote);
        At += 6;
      }
    }
    return Out;
  };

  std::ostringstream Out;
  Out << "$GuiPid = " << Request.GuiPid << "\n"
      << "$WorkerPid = " << Request.WorkerPid << "\n"
      << "$Archive = " << quote(Request.ArchivePath) << "\n"
      << "$InstallRoot = " << quote(Request.InstallRoot) << "\n"
      << "$Relaunch = "
      << quote(Request.Relaunch ? Request.RelaunchPath : std::string()) << "\n"
      << "$Expected = " << quote(Request.ArchiveSha256) << "\n"
      << "$HelperDir = " << quote(Request.HelperDirectory) << "\n"
      << "$MachineArguments = " << quote(*Machine) << "\n"
      << "$UserArguments = " << quote(*User) << "\n";

  Out << R"NEVERD_PS($ErrorActionPreference = 'Stop'
$Lock = $null
$Started = $false
$Message = $null
try {
  [Environment]::CurrentDirectory = $HelperDir
  Set-Location -LiteralPath $HelperDir
  $InstallRoot = $InstallRoot.Replace('/', '\').TrimEnd('\')
  $Deadline = [DateTime]::UtcNow.AddSeconds(120)
  while ($true) {
    $Busy = $false
    foreach ($Id in @($GuiPid, $WorkerPid)) {
      if ($Id -gt 0) {
        $Waiting = Get-Process -Id $Id -ErrorAction SilentlyContinue
        if ($null -ne $Waiting) { $Busy = $true }
      }
    }
    foreach ($Worker in @(Get-Process -Name 'neverd-worker' -ErrorAction SilentlyContinue)) {
      try {
        if ($Worker.Path -and $Worker.Path.StartsWith($InstallRoot + '\', [StringComparison]::OrdinalIgnoreCase)) {
          $Busy = $true
        }
      } catch {}
    }
    if (-not $Busy) { break }
    if ([DateTime]::UtcNow -ge $Deadline) {
      throw 'Timed out waiting for NeverD to close. Close all NeverD processes and try again.'
    }
    Start-Sleep -Milliseconds 250
  }

  # Keep the verified installer readable but prevent modification or deletion.
  $Lock = [IO.File]::Open($Archive, [IO.FileMode]::Open, [IO.FileAccess]::Read, [IO.FileShare]::Read)
  $Sha = [Security.Cryptography.SHA256]::Create()
  try {
    $Actual = ([BitConverter]::ToString($Sha.ComputeHash($Lock))).Replace('-', '').ToLowerInvariant()
  } finally {
    $Sha.Dispose()
  }
  if ($Actual -ne $Expected.ToLowerInvariant()) {
    throw 'The downloaded installer does not match the expected SHA-256. The installer was not run.'
  }

  $Scopes = @()
  foreach ($ScopeName in @('Machine', 'User')) {
    $Hive = if ($ScopeName -eq 'Machine') { [Microsoft.Win32.RegistryHive]::LocalMachine } else { [Microsoft.Win32.RegistryHive]::CurrentUser }
    $Base = [Microsoft.Win32.RegistryKey]::OpenBaseKey($Hive, [Microsoft.Win32.RegistryView]::Registry64)
    try {
      $Key = $Base.OpenSubKey('Software\Microsoft\Windows\CurrentVersion\Uninstall\NeverD')
      if ($null -ne $Key) {
        try {
          $Location = [string]$Key.GetValue('InstallLocation', '')
          if ($Location) {
            $Registered = [IO.Path]::GetFullPath($Location.Replace('/', '\')).TrimEnd('\')
            if ([string]::Equals($Registered, [IO.Path]::GetFullPath($InstallRoot).TrimEnd('\'), [StringComparison]::OrdinalIgnoreCase)) {
              $Scopes += $ScopeName
            }
          }
        } finally { $Key.Dispose() }
      }
    } finally { $Base.Dispose() }
  }
  if ($Scopes.Count -ne 1) {
    throw 'This NeverD directory is not registered as a single installed copy. Install the newer setup package manually or use the portable ZIP.'
  }

  $Info = New-Object System.Diagnostics.ProcessStartInfo
  $Info.FileName = $Archive
  $Info.WorkingDirectory = $HelperDir
  $Info.UseShellExecute = $true
  if ($Scopes[0] -eq 'Machine') {
    $Info.Arguments = $MachineArguments
    $Info.Verb = 'runas'
  } else {
    $Info.Arguments = $UserArguments
  }

  try {
    $Process = [System.Diagnostics.Process]::Start($Info)
    if ($null -eq $Process) { throw 'Windows did not start the installer.' }
  } catch {
    $Cancelled = $false
    $Cause = $_.Exception
    while ($null -ne $Cause) {
      if ($Cause -is [System.ComponentModel.Win32Exception] -and $Cause.NativeErrorCode -eq 1223) {
        $Cancelled = $true
      }
      $Cause = $Cause.InnerException
    }
    if ($Cancelled) {
      throw 'Administrator permission was declined. The update was cancelled.'
    }
    throw
  }
  $Started = $true
  # Wait only for the installer, not for the NeverD process it relaunches.
  $Process.WaitForExit()
  $ExitCode = $Process.ExitCode
  $Process.Dispose()
  if ($ExitCode -eq 1223) {
    $Started = $false
    throw 'Administrator permission was declined. The update was cancelled.'
  }
  if ($ExitCode -ne 0) {
    throw "The NeverD installer exited with code $ExitCode."
  }
} catch {
  $Message = 'NeverD update failed: ' + $_.Exception.Message
  if (-not $Started) {
    $Message += [Environment]::NewLine + 'The current installation was not changed.'
  }
} finally {
  if ($null -ne $Lock) { $Lock.Dispose() }
}

if ($null -ne $Message) {
  [Console]::Error.WriteLine($Message)
  try {
    [IO.File]::WriteAllText((Join-Path $HelperDir 'windows-installer-update.log'), $Message)
  } catch {}
  try {
    Add-Type -AssemblyName System.Windows.Forms
    [void][System.Windows.Forms.MessageBox]::Show($Message, 'NeverD Update', 'OK', 'Error')
  } catch {}
  if (-not [string]::IsNullOrWhiteSpace($Relaunch) -and [IO.File]::Exists($Relaunch)) {
    try { Start-Process -FilePath $Relaunch } catch {}
  }
  exit 1
}
Remove-Item -LiteralPath $PSCommandPath -Force -ErrorAction SilentlyContinue
exit 0
)NEVERD_PS";
  return Out.str();
}
bool portableApplyRequestIsSafe(const PortableApplyRequest &Request,
                                std::string *Error) {
  if (!installModeUsesUpdateHelper(Request.Mode)) {
    setError(Error, "install mode is not a portable archive");
    return false;
  }
  if (!updatePathIsSafe(Request.ArchivePath, Error) ||
      !updatePathIsSafe(Request.InstallRoot, Error) ||
      !updatePathIsSafe(Request.HelperDirectory, Error))
    return false;
  if (Request.Relaunch && !updatePathIsSafe(Request.RelaunchPath, Error))
    return false;
  if (!Request.Relaunch && !Request.RelaunchPath.empty() &&
      !updatePathIsSafe(Request.RelaunchPath, Error))
    return false;
  const fs::path Root = pathFromUTF8(Request.InstallRoot);
  if (isForbiddenRoot(Root)) {
    setError(Error, "install root is a system or home directory");
    return false;
  }
  std::error_code ExistsError;
  if (fs::exists(Root / "CMakeCache.txt", ExistsError)) {
    setError(Error, "refusing to replace a build directory");
    return false;
  }
  if (pathInside(pathFromUTF8(Request.HelperDirectory), Root)) {
    setError(Error, "helper directory must stay outside the install root");
    return false;
  }
  if (pathInside(pathFromUTF8(Request.ArchivePath), Root)) {
    setError(Error, "archive must stay outside the install root");
    return false;
  }
  if (!support::isSha256Hex(Request.ArchiveSha256)) {
    setError(Error, "archive digest is missing");
    return false;
  }
  if (Request.Mode == InstallMode::WindowsInstaller &&
      !windowsInstallerArguments(Request, WindowsInstallScope::Machine, Error))
    return false;
  return true;
}

std::optional<PortableApplyPlan>
planPortableApply(const PortableApplyRequest &Request, std::string *Error) {
  if (!portableApplyRequestIsSafe(Request, Error))
    return std::nullopt;
  PortableApplyPlan Plan;
  Plan.StagingDirectory = Request.InstallRoot + ".neverd-update-staging";
  Plan.BackupDirectory = Request.InstallRoot + ".neverd-update-backup";
#ifdef _WIN32
  Plan.HelperPath = pathToUTF8(pathFromUTF8(Request.HelperDirectory) /
                               (Request.Mode == InstallMode::WindowsInstaller
                                    ? "apply-windows-installer-update.ps1"
                                    : "apply-portable-update.ps1"));
  Plan.LaunchCommand = {"powershell.exe", "-NoProfile", "-ExecutionPolicy",
                        "Bypass",         "-File",      Plan.HelperPath};
#else
  Plan.HelperPath = pathToUTF8(pathFromUTF8(Request.HelperDirectory) /
                               "apply-portable-update.sh");
  Plan.LaunchCommand = {"/bin/sh", Plan.HelperPath};
#endif
  return Plan;
}

std::optional<std::string>
writePortableApplyHelper(const PortableApplyRequest &Request,
                         std::string *Error) {
  auto Plan = planPortableApply(Request, Error);
  if (!Plan)
    return std::nullopt;
  std::error_code DirError;
  fs::create_directories(pathFromUTF8(Request.HelperDirectory), DirError);
  if (DirError) {
    setError(Error, "cannot create helper directory");
    return std::nullopt;
  }
  std::string Script;
  if (Request.Mode == InstallMode::WindowsInstaller) {
    auto Generated = windowsInstallerUpdateScript(Request, Error);
    if (!Generated)
      return std::nullopt;
    Script = std::move(*Generated);
  } else {
#ifdef _WIN32
    Script = windowsHelperScript(Request, *Plan);
#else
    Script = unixHelperScript(Request, *Plan);
#endif
  }
  std::ofstream Out(pathFromUTF8(Plan->HelperPath), std::ios::binary);
  if (!Out) {
    setError(Error, "cannot write helper script");
    return std::nullopt;
  }
#ifdef _WIN32
  // Windows PowerShell 5.1 assumes the system code page without a UTF-8 BOM.
  Out << "\xEF\xBB\xBF";
#endif
  Out << Script;
  Out.close();
#ifndef _WIN32
  ::chmod(Plan->HelperPath.c_str(), 0755);
#endif
  return Plan->HelperPath;
}

bool extractUpdateArchive(std::string_view ArchivePath,
                          std::string_view Destination, std::string *Error) {
  std::error_code DirError;
  fs::create_directories(pathFromUTF8(Destination), DirError);
  if (DirError) {
    setError(Error, "cannot create extract directory");
    return false;
  }
  const std::string Archive(ArchivePath);
  const std::string Dest(Destination);
  int Status = 1;
  if (Archive.size() >= 4 &&
      Archive.compare(Archive.size() - 4, 4, ".zip") == 0) {
#ifdef _WIN32
    Status = runCommand({"powershell.exe", "-NoProfile", "-Command",
                         "Expand-Archive -LiteralPath " +
                             powershellQuote(Archive) + " -DestinationPath " +
                             powershellQuote(Dest) + " -Force"});
#else
    Status = runCommand({"unzip", "-q", Archive, "-d", Dest});
#endif
  } else {
    Status = runCommand({"tar", "-xJf", Archive, "-C", Dest});
  }
  if (Status != 0) {
    setError(Error, "archive extract failed");
    return false;
  }
  return true;
}

std::string portablePayloadRoot(std::string_view ExtractedDirectory) {
  const fs::path Root = pathFromUTF8(ExtractedDirectory);
  std::error_code Error;
  if (fs::exists(Root / "bin", Error) || fs::exists(Root / "NeverD.app", Error))
    return pathToUTF8(Root);
  std::vector<fs::path> Children;
  for (const auto &Entry : fs::directory_iterator(Root, Error))
    Children.push_back(Entry.path());
  if (Children.size() == 1 && fs::is_directory(Children[0], Error))
    return pathToUTF8(Children[0]);
  return pathToUTF8(Root);
}

bool swapPortableDirectories(std::string_view InstallRoot,
                             std::string_view PayloadRoot,
                             std::string_view BackupDirectory,
                             std::string *Error) {
  const fs::path Root = pathFromUTF8(InstallRoot);
  const fs::path Payload = pathFromUTF8(PayloadRoot);
  const fs::path Backup = pathFromUTF8(BackupDirectory);
  std::error_code OpError;
  fs::remove_all(Backup, OpError);
  fs::rename(Root, Backup, OpError);
  if (OpError) {
    setError(Error, "cannot move the current install aside");
    return false;
  }
  fs::rename(Payload, Root, OpError);
  if (OpError) {
    std::error_code RestoreError;
    fs::rename(Backup, Root, RestoreError);
    setError(Error, RestoreError
                        ? "portable swap failed and rollback failed"
                        : "portable swap failed; restored the previous "
                          "install");
    return false;
  }
  fs::remove_all(Backup, OpError);
  return true;
}

bool applyPortableArchive(const PortableApplyRequest &Request,
                          std::string *Error) {
  if (!installModeIsPortable(Request.Mode)) {
    setError(Error, "install mode is not a portable archive");
    return false;
  }
  auto Plan = planPortableApply(Request, Error);
  if (!Plan)
    return false;
  const auto Actual = support::sha256FileHex(pathFromUTF8(Request.ArchivePath));
  if (Actual.empty() || support::lowerSha256Hex(Actual) !=
                            support::lowerSha256Hex(Request.ArchiveSha256)) {
    setError(Error, "archive digest mismatch");
    return false;
  }
  std::error_code OpError;
  fs::remove_all(pathFromUTF8(Plan->StagingDirectory), OpError);
  if (!extractUpdateArchive(Request.ArchivePath, Plan->StagingDirectory, Error))
    return false;
  const auto Payload = portablePayloadRoot(Plan->StagingDirectory);
  if (installModeIsCli(Request.Mode))
    preserveCliUserData(pathFromUTF8(Request.InstallRoot),
                        pathFromUTF8(Payload));
  if (!swapPortableDirectories(Request.InstallRoot, Payload,
                               Plan->BackupDirectory, Error))
    return false;
  fs::remove_all(pathFromUTF8(Plan->StagingDirectory), OpError);
  return true;
}

} // namespace neverd::update
