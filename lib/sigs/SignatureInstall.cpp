//===- SignatureInstall.cpp - Locate and install signature trees ----------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//

#include "neverd/sigs/SignatureInstall.h"

#include "neverd/support/Checksum.h"
#include "neverd/support/FilePath.h"

#include <cstdlib>
#include <nlohmann/json.hpp>
#include <system_error>
#include <utility>
#include <vector>

#ifdef __APPLE__
#include <TargetConditionals.h>
#if TARGET_OS_OSX
#include <CoreFoundation/CoreFoundation.h>
#include <Security/SecBase.h>
#include <Security/SecCode.h>
#endif
#endif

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

#if defined(__APPLE__) && TARGET_OS_OSX
// A local arm64 build normally has an ad-hoc code signature too. Only
// certificate-backed distributions keep their downloads in user data.
// This is a layout decision, not a check of the publisher's identity.
bool hasSigningCertificate() {
  SecCodeRef Self = nullptr;
  if (SecCodeCopySelf(kSecCSDefaultFlags, &Self) != errSecSuccess)
    return false;
  CFDictionaryRef Info = nullptr;
  const auto Status =
      SecCodeCopySigningInformation(Self, kSecCSSigningInformation, &Info);
  CFRelease(Self);
  if (Status != errSecSuccess || !Info)
    return false;
  const auto Certificates = static_cast<CFArrayRef>(
      CFDictionaryGetValue(Info, kSecCodeInfoCertificates));
  const bool Signed = Certificates && CFArrayGetCount(Certificates) > 0;
  CFRelease(Info);
  return Signed;
}
#endif

std::filesystem::path portableDirectory(const std::filesystem::path &Bin) {
  // Local GUI builds have a MacOS/signature -> ../../../signature link.
  // The target may not exist yet; do not replace the link with a directory.
  if (Bin.filename() == "MacOS" && Bin.parent_path().filename() == "Contents") {
    const auto Bundle = Bin.parent_path().parent_path();
    if (Bundle.extension() == ".app")
      return Bundle.parent_path();
  }
  return Bin;
}

std::filesystem::path envPath(const char *Name) {
  const char *Value = std::getenv(Name);
  if (!Value || !*Value)
    return {};
  return neverd::pathFromUTF8(Value);
}

bool usableFallback(const std::filesystem::path &Path) {
  return signatureDirectoryPresent(Path) && signatureTreeLooksValid(Path);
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

bool envSet(const char *Name) {
  const char *Value = std::getenv(Name);
  return Value && *Value;
}

bool endsWith(std::string_view Text, std::string_view Suffix) {
  return Text.size() >= Suffix.size() &&
         Text.substr(Text.size() - Suffix.size()) == Suffix;
}

using Json = nlohmann::json;

std::string jsonStringField(const Json &Object, const char *Key) {
  const auto Field = Object.find(Key);
  if (Field == Object.end() || !Field->is_string())
    return {};
  return Field->get<std::string>();
}

bool jsonTrueField(const Json &Object, const char *Key) {
  const auto Field = Object.find(Key);
  return Field != Object.end() && Field->is_boolean() && Field->get<bool>();
}

SignatureDownloadSource pinnedSignatureDownload(std::string_view Version) {
  SignatureDownloadSource Source;
  Source.ArchiveName = signatureArchiveName(Version);
  Source.ArchiveURL = signatureArchiveURL(Version);
  Source.SumsURL = signatureSumsURL(Version);
  return Source;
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

SignatureTreeQuery
SignatureTreeQuery::forExecutable(const std::filesystem::path &Directory) {
  SignatureTreeQuery Query;
  Query.ExecutableDir = Directory;
#if defined(__APPLE__) && TARGET_OS_OSX
  static const bool Signed = hasSigningCertificate();
  Query.SignedPackage = Signed;
#endif
  return Query;
}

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
  const auto Root = neverd::support::userNeverDDataDirectory();
  if (Root.empty())
    return {};
  return Root / "signature";
}

std::filesystem::path systemSignatureDirectory() {
#ifdef __APPLE__
  return "/Library/Application Support/NeverD/signature";
#else
  return {};
#endif
}

std::filesystem::path resolveSignatureTree(const SignatureTreeQuery &Query) {
  if (!Query.ExecutableDir.empty()) {
    const auto Relative = Query.ExecutableDir / "signature";
    if (signatureDirectoryPresent(Relative))
      return Relative;
    if (!Query.SignedPackage) {
      const auto Portable = signatureInstallDirectory(Query);
      if (Portable != Relative && signatureDirectoryPresent(Portable))
        return Portable;
    }
  }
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
  if (!Query.SignedPackage)
    return {};
  if (auto User = userSignatureDirectory(); usableFallback(User))
    return User;
  if (auto System = systemSignatureDirectory(); usableFallback(System))
    return System;
  return {};
}

std::filesystem::path
signatureInstallDirectory(const SignatureTreeQuery &Query) {
  if (Query.SignedPackage)
    return userSignatureDirectory();
  const auto Root = portableDirectory(Query.ExecutableDir);
  if (Root.empty())
    return {};
  return Root / "signature";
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

bool signatureDownloadNeedsReleaseQuery() {
  return !envSet("NEVERD_SIGNATURE_URL") && !envSet("NEVERD_SIGNATURE_TAG");
}

std::string signatureReleasesAPIURL() {
  if (const char *URL = std::getenv("NEVERD_SIGNATURE_RELEASES_API_URL");
      URL && *URL)
    return URL;
  return neverd::support::defaultGitHubReleasesAPIURL();
}

std::string signatureGitHubUserAgent(std::string_view Version) {
  std::string Agent = "NeverD";
  if (!Version.empty()) {
    Agent += "/";
    Agent += Version;
  }
  return Agent;
}

SignatureDownloadSource signatureAssetsFromReleasesJSON(std::string_view JSON) {
  SignatureDownloadSource Source;
  Json Root;
  try {
    Root = Json::parse(JSON);
  } catch (const Json::exception &) {
    return Source;
  }
  if (!Root.is_array())
    return Source;
  for (const Json &Release : Root) {
    if (!Release.is_object())
      continue;
    if (jsonTrueField(Release, "draft"))
      continue;
    const auto Assets = Release.find("assets");
    if (Assets == Release.end() || !Assets->is_array())
      continue;
    std::string ArchiveName;
    std::string ArchiveURL;
    std::string SumsURL;
    for (const Json &Asset : *Assets) {
      if (!Asset.is_object())
        continue;
      const std::string Name = jsonStringField(Asset, "name");
      const std::string URL = jsonStringField(Asset, "browser_download_url");
      if (Name.empty() || URL.empty())
        continue;
      if (ArchiveURL.empty() && endsWith(Name, "-signatures.tar.xz")) {
        ArchiveName = Name;
        ArchiveURL = URL;
        const auto Size = Asset.find("size");
        if (Size != Asset.end() && Size->is_number_unsigned())
          Source.ArchiveSize = Size->get<uint64_t>();
      } else if (Name == "SHA256SUMS") {
        SumsURL = URL;
      }
    }
    if (ArchiveURL.empty())
      continue;
    Source.ArchiveName = std::move(ArchiveName);
    Source.ArchiveURL = std::move(ArchiveURL);
    Source.SumsURL = std::move(SumsURL);
    return Source;
  }
  return Source;
}

SignatureDownloadSource
resolveSignatureDownload(std::string_view Version,
                         std::string_view ReleasesJSON) {
  if (!signatureDownloadNeedsReleaseQuery())
    return pinnedSignatureDownload(Version);
  auto Discovered = signatureAssetsFromReleasesJSON(ReleasesJSON);
  if (Discovered.ArchiveURL.empty())
    return pinnedSignatureDownload(Version);
  if (envSet("NEVERD_SIGNATURE_SUMS_URL"))
    Discovered.SumsURL = signatureSumsURL(Version);
  return Discovered;
}

std::string sha256FromSums(std::string_view Sums, std::string_view FileName) {
  return neverd::support::sha256FromSums(Sums, FileName)
      .value_or(std::string());
}

std::string expectedSignatureDigest(std::string_view Sums,
                                    std::string_view ArchiveName) {
  if (const char *Digest = std::getenv("NEVERD_SIGNATURE_SHA256");
      Digest && *Digest) {
    if (neverd::support::isSha256Hex(Digest))
      return neverd::support::lowerSha256Hex(Digest);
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
