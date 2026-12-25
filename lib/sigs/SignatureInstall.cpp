//===- SignatureInstall.cpp - Locate and install signature trees ----------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//

#include "neverd/sigs/SignatureInstall.h"

#include "neverd/support/FilePath.h"

#include <cstdlib>
#include <system_error>
#include <vector>

#ifdef _WIN32
#include <process.h>
#include <windows.h>
#else
#include <spawn.h>
#include <sys/wait.h>
#include <unistd.h>
extern char **environ;
#endif

namespace neverd::sigs {
namespace {

std::filesystem::path envPath(const char *Name) {
  const char *Value = std::getenv(Name);
  if (!Value || !*Value)
    return {};
  return std::filesystem::u8path(Value);
}

std::filesystem::path homeDirectory() {
#ifdef _WIN32
  if (auto Home = envPath("USERPROFILE"); !Home.empty())
    return Home;
#endif
  return envPath("HOME");
}

bool usableFallback(const std::filesystem::path &Path) {
  return signatureDirectoryPresent(Path) && signatureTreeLooksValid(Path);
}

std::string strip(std::string_view Text) {
  while (!Text.empty() && (Text.front() == ' ' || Text.front() == '\t'))
    Text.remove_prefix(1);
  while (!Text.empty() &&
         (Text.back() == ' ' || Text.back() == '\t' || Text.back() == '\r'))
    Text.remove_suffix(1);
  return std::string(Text);
}

bool hexDigest(std::string_view Text) {
  if (Text.size() != 64)
    return false;
  for (char C : Text) {
    const bool Digit = C >= '0' && C <= '9';
    const bool Lower = C >= 'a' && C <= 'f';
    const bool Upper = C >= 'A' && C <= 'F';
    if (!Digit && !Lower && !Upper)
      return false;
  }
  return true;
}

std::string lowerHex(std::string Text) {
  for (char &C : Text)
    if (C >= 'A' && C <= 'F')
      C = static_cast<char>(C - 'A' + 'a');
  return Text;
}

std::filesystem::path findExtractedTree(const std::filesystem::path &Root) {
  if (signatureTreeLooksValid(Root))
    return Root;
  const auto Nested = Root / "signature";
  if (signatureTreeLooksValid(Nested))
    return Nested;
  return {};
}

void removeTree(const std::filesystem::path &Path) {
  std::error_code EC;
  std::filesystem::remove_all(Path, EC);
}

bool runTarExtract(const std::filesystem::path &Archive,
                   const std::filesystem::path &Destination,
                   std::string &Error) {
#ifdef _WIN32
  const std::wstring Tar = L"tar.exe";
  std::wstring Command = L"tar.exe -xJf \"" + Archive.wstring() + L"\" -C \"" +
                         Destination.wstring() + L"\"";
  STARTUPINFOW Start{};
  Start.cb = sizeof(Start);
  PROCESS_INFORMATION Process{};
  std::vector<wchar_t> Mutable(Command.begin(), Command.end());
  Mutable.push_back(0);
  if (!CreateProcessW(nullptr, Mutable.data(), nullptr, nullptr, FALSE,
                      CREATE_NO_WINDOW, nullptr, nullptr, &Start, &Process)) {
    Error = "cannot start tar.exe to extract the signature archive";
    return false;
  }
  WaitForSingleObject(Process.hProcess, INFINITE);
  DWORD Code = 1;
  GetExitCodeProcess(Process.hProcess, &Code);
  CloseHandle(Process.hThread);
  CloseHandle(Process.hProcess);
  if (Code != 0) {
    Error = "tar.exe could not extract the signature archive";
    return false;
  }
  return true;
#else
  const std::string ArchiveUTF8 = pathToUTF8(Archive);
  const std::string DestinationUTF8 = pathToUTF8(Destination);
  const char *Tar = "/usr/bin/tar";
  if (!std::filesystem::exists(Tar))
    Tar = "tar";
  char *const Args[] = {const_cast<char *>(Tar),
                        const_cast<char *>("-xJf"),
                        const_cast<char *>(ArchiveUTF8.c_str()),
                        const_cast<char *>("-C"),
                        const_cast<char *>(DestinationUTF8.c_str()),
                        nullptr};
  pid_t Pid = 0;
  if (posix_spawnp(&Pid, Tar, nullptr, nullptr, Args, environ) != 0) {
    Error = "cannot start tar to extract the signature archive";
    return false;
  }
  int Status = 0;
  if (waitpid(Pid, &Status, 0) < 0 || !WIFEXITED(Status) ||
      WEXITSTATUS(Status) != 0) {
    Error = "tar could not extract the signature archive";
    return false;
  }
  return true;
#endif
}

} // namespace

bool signatureDirectoryPresent(const std::filesystem::path &Path) {
  std::error_code EC;
  return std::filesystem::is_directory(Path, EC) && !EC;
}

bool signatureTreeLooksValid(const std::filesystem::path &Path) {
  if (!signatureDirectoryPresent(Path))
    return false;
  for (const char *Name : {"pe", "elf", "macho", "features"})
    if (!signatureDirectoryPresent(Path / Name))
      return false;
  return true;
}

std::filesystem::path userSignatureDirectory() {
#ifdef __APPLE__
  const auto Home = homeDirectory();
  if (Home.empty())
    return {};
  return Home / "Library" / "Application Support" / "NeverD" / "signature";
#elif defined(_WIN32)
  if (auto Local = envPath("LOCALAPPDATA"); !Local.empty())
    return Local / "NeverD" / "signature";
  const auto Home = homeDirectory();
  if (Home.empty())
    return {};
  return Home / "AppData" / "Local" / "NeverD" / "signature";
#else
  if (auto Xdg = envPath("XDG_DATA_HOME"); !Xdg.empty())
    return Xdg / "NeverD" / "signature";
  const auto Home = homeDirectory();
  if (Home.empty())
    return {};
  return Home / ".local" / "share" / "NeverD" / "signature";
#endif
}

std::filesystem::path systemSignatureDirectory() {
#ifdef __APPLE__
  return "/Library/Application Support/NeverD/signature";
#else
  return {};
#endif
}

std::filesystem::path resolveSignatureTree(const SignatureTreeQuery &Query) {
  const auto Relative = Query.ExecutableDir / "signature";
  if (signatureDirectoryPresent(Relative))
    return Relative;
  if (Query.LegacyCliPaths) {
    const auto Beside = Query.ExecutableDir / "signatures";
    if (signatureDirectoryPresent(Beside))
      return Beside;
    const auto Working =
        (Query.WorkingDirectory.empty() ? std::filesystem::current_path()
                                        : Query.WorkingDirectory) /
        "signatures";
    if (signatureDirectoryPresent(Working))
      return Working;
  }
  if (auto Override = envPath("NEVERD_SIGNATURE_DIR"); usableFallback(Override))
    return Override;
  if (auto User = userSignatureDirectory(); usableFallback(User))
    return User;
  if (auto System = systemSignatureDirectory(); usableFallback(System))
    return System;
  return {};
}

std::filesystem::path signatureInstallDirectory() {
  return userSignatureDirectory();
}

std::string signatureReleaseTag(std::string_view Version) {
  if (const char *Tag = std::getenv("NEVERD_SIGNATURE_TAG"); Tag && *Tag)
    return Tag;
  return std::string("v") + std::string(Version);
}

std::string signatureArchiveName(std::string_view Version) {
  std::string Tag = signatureReleaseTag(Version);
  if (!Tag.empty() && Tag.front() == 'v')
    Tag.erase(Tag.begin());
  if (Tag.empty())
    Tag = std::string(Version);
  return "neverd-" + Tag + "-signatures.tar.xz";
}

std::string signatureArchiveURL(std::string_view Version) {
  if (const char *URL = std::getenv("NEVERD_SIGNATURE_URL"); URL && *URL)
    return URL;
  return "https://github.com/NeverSight/NeverD/releases/download/" +
         signatureReleaseTag(Version) + "/" + signatureArchiveName(Version);
}

std::string signatureSumsURL(std::string_view Version) {
  if (const char *URL = std::getenv("NEVERD_SIGNATURE_SUMS_URL"); URL && *URL)
    return URL;
  const auto Archive = signatureArchiveURL(Version);
  const auto Slash = Archive.rfind('/');
  if (Slash == std::string::npos)
    return "SHA256SUMS";
  return Archive.substr(0, Slash + 1) + "SHA256SUMS";
}

std::string sha256FromSums(std::string_view Sums, std::string_view FileName) {
  while (!Sums.empty()) {
    const auto LineEnd = Sums.find('\n');
    const auto Line = strip(Sums.substr(0, LineEnd));
    if (LineEnd == std::string_view::npos)
      Sums = {};
    else
      Sums.remove_prefix(LineEnd + 1);
    if (Line.size() < 66)
      continue;
    const auto Digest = Line.substr(0, 64);
    if (!hexDigest(Digest))
      continue;
    auto Rest = std::string_view(Line).substr(64);
    while (!Rest.empty() && (Rest.front() == ' ' || Rest.front() == '\t'))
      Rest.remove_prefix(1);
    if (!Rest.empty() && Rest.front() == '*')
      Rest.remove_prefix(1);
    if (Rest == FileName)
      return lowerHex(Digest);
  }
  return {};
}

std::string expectedSignatureDigest(std::string_view Sums,
                                    std::string_view ArchiveName) {
  if (const char *Digest = std::getenv("NEVERD_SIGNATURE_SHA256");
      Digest && *Digest) {
    if (hexDigest(Digest))
      return lowerHex(Digest);
  }
  return sha256FromSums(Sums, ArchiveName);
}

bool installSignatureArchive(const std::filesystem::path &Archive,
                             const std::filesystem::path &Destination,
                             std::string &Error) {
  Error.clear();
  if (Destination.empty()) {
    Error = "no signature install directory";
    return false;
  }
  std::error_code EC;
  std::filesystem::create_directories(Destination.parent_path(), EC);
  if (EC) {
    Error = "cannot create " + pathToUTF8(Destination.parent_path()) + ": " +
            EC.message();
    return false;
  }
  const auto Staging = Destination.parent_path() /
                       (Destination.filename().string() + ".partial");
  removeTree(Staging);
  std::filesystem::create_directories(Staging, EC);
  if (EC) {
    Error = "cannot create " + pathToUTF8(Staging) + ": " + EC.message();
    return false;
  }
  if (!runTarExtract(Archive, Staging, Error)) {
    removeTree(Staging);
    return false;
  }
  const auto Extracted = findExtractedTree(Staging);
  if (Extracted.empty()) {
    removeTree(Staging);
    Error =
        "the signature archive does not contain pe, elf, macho and features";
    return false;
  }
  const auto Ready =
      Destination.parent_path() / (Destination.filename().string() + ".ready");
  removeTree(Ready);
  if (Extracted == Staging) {
    std::filesystem::rename(Staging, Ready, EC);
  } else {
    std::filesystem::rename(Extracted, Ready, EC);
    removeTree(Staging);
  }
  if (EC) {
    removeTree(Staging);
    removeTree(Ready);
    Error = "cannot stage the extracted signature tree: " + EC.message();
    return false;
  }
  const auto Previous = Destination.parent_path() /
                        (Destination.filename().string() + ".previous");
  removeTree(Previous);
  if (signatureDirectoryPresent(Destination) ||
      std::filesystem::exists(Destination, EC)) {
    std::filesystem::rename(Destination, Previous, EC);
    if (EC) {
      removeTree(Ready);
      Error = "cannot replace " + pathToUTF8(Destination) + ": " + EC.message();
      return false;
    }
  }
  std::filesystem::rename(Ready, Destination, EC);
  if (EC) {
    if (std::filesystem::exists(Previous))
      std::filesystem::rename(Previous, Destination, EC);
    removeTree(Ready);
    Error = "cannot install " + pathToUTF8(Destination) + ": " + EC.message();
    return false;
  }
  removeTree(Previous);
  return signatureTreeLooksValid(Destination);
}

} // namespace neverd::sigs
