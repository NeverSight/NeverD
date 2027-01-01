//===- NeverDSignatureFetch.cpp - Download the signature library ----------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//

#include "NeverDSignatureFetch.h"

#include "NeverDSkillHint.h"
#include "NeverDSymbolDownload.h"

#include "neverd/Common.h"
#include "neverd/sigs/SignatureInstall.h"
#include "neverd/support/Checksum.h"
#include "neverd/support/FilePath.h"
#include "neverd/support/SHA256.h"

#include "llvm/Support/FileSystem.h"
#include "llvm/Support/WithColor.h"
#include "llvm/Support/raw_ostream.h"

#include <cstdio>
#include <fstream>
#include <iostream>
#include <string>
#include <vector>

namespace neverd::cli {
namespace {

constexpr long long SignatureArchiveMaxBytes = 8LL * 1024 * 1024 * 1024;
constexpr long SignatureArchiveTimeoutSeconds = 4 * 60 * 60;
constexpr long long SignatureReleasesMaxBytes = 32LL * 1024 * 1024;
constexpr long SignatureReleasesTimeoutSeconds = 60;

std::string readFile(const std::filesystem::path &Path) {
  std::ifstream In(Path, std::ios::binary);
  if (!In)
    return {};
  return std::string(std::istreambuf_iterator<char>(In),
                     std::istreambuf_iterator<char>());
}

void reportProgress(uint64_t Received, uint64_t Total) {
  if (Total)
    llvm::errs() << "\rDownloading signatures " << Received << "/" << Total
                 << " bytes   ";
  else
    llvm::errs() << "\rDownloading signatures " << Received << " bytes   ";
  llvm::errs().flush();
}

std::string humanSize(uint64_t Bytes) {
  char Text[64];
  if (Bytes >= 1000ULL * 1000 * 1000)
    std::snprintf(Text, sizeof(Text), "%.1f GB", Bytes / 1e9);
  else if (Bytes >= 1000ULL * 1000)
    std::snprintf(Text, sizeof(Text), "%.1f MB", Bytes / 1e6);
  else
    std::snprintf(Text, sizeof(Text), "%llu bytes",
                  static_cast<unsigned long long>(Bytes));
  return Text;
}

/// Asks before the large download: 1 to go on, 0 when declined or when
/// nothing can answer and --yes was not given.
int confirmSignatureDownload(const neverd::sigs::SignatureDownloadSource &Source,
                             bool Yes) {
  if (Yes)
    return 1;
  const std::string Size = Source.ArchiveSize ? humanSize(Source.ArchiveSize)
                                              : std::string("size unknown");
  if (!interactiveTerminal()) {
    llvm::errs() << "The signature library (" << Size
                 << ") is not installed. Run neverd sigs --fetch --yes to "
                    "download it.\n";
    return 0;
  }
  llvm::errs() << "Download the signature library (" << Size << ") from "
               << Source.ArchiveURL << "? [y/N] ";
  llvm::errs().flush();
  std::string Answer;
  if (!std::getline(std::cin, Answer))
    return 0;
  const auto First = Answer.find_first_not_of(" \t\r");
  if (First == std::string::npos)
    return 0;
  return Answer[First] == 'y' || Answer[First] == 'Y' ? 1 : 0;
}

std::string discoverSignatureReleases(const std::filesystem::path &Work) {
  const auto Listing = Work / "releases.json";
  const std::string UserAgent =
      neverd::sigs::signatureGitHubUserAgent(VersionString);
  const std::vector<std::string> Headers = {
      std::string("Accept: ") + neverd::sigs::SignatureGitHubJSONAccept};
  const auto Result =
      fetchURL(neverd::sigs::signatureReleasesAPIURL(), Listing, {},
               SignatureReleasesMaxBytes, SignatureReleasesTimeoutSeconds,
               UserAgent, Headers);
  if (Result.Status != 200)
    return {};
  return readFile(Listing);
}

} // namespace

neverd::sigs::SignatureTreeQuery cliSignatureTreeQuery(const char *Argv0) {
  static int Anchor;
  const auto Executable =
      neverd::pathFromUTF8(llvm::sys::fs::getMainExecutable(Argv0, &Anchor));
  auto Query =
      neverd::sigs::SignatureTreeQuery::forExecutable(Executable.parent_path());
  Query.LegacyCliPaths = true;
  return Query;
}

int runSigFetch(const char *Argv0, bool Yes) {
  const auto Destination =
      neverd::sigs::signatureInstallDirectory(cliSignatureTreeQuery(Argv0));
  if (Destination.empty()) {
    llvm::WithColor::error() << "cannot resolve the signature directory\n";
    return 1;
  }
  std::error_code EC;
  std::filesystem::create_directories(Destination.parent_path(), EC);
  if (EC) {
    llvm::WithColor::error()
        << "cannot create " << neverd::pathToUTF8(Destination.parent_path())
        << ": " << EC.message() << "\n";
    return 1;
  }

  const auto Work = Destination.parent_path() / "signature-download";
  std::filesystem::create_directories(Work, EC);

  std::string ReleasesJSON;
  const bool Discover = neverd::sigs::signatureDownloadNeedsReleaseQuery();
  if (Discover)
    ReleasesJSON = discoverSignatureReleases(Work);
  const auto Source =
      neverd::sigs::resolveSignatureDownload(VersionString, ReleasesJSON);
  if (Discover && neverd::sigs::signatureAssetsFromReleasesJSON(ReleasesJSON)
                      .ArchiveURL.empty())
    llvm::errs() << "Could not find a signature archive on GitHub Releases; "
                    "trying "
                 << Source.ArchiveURL << "\n";

  const auto SumsFile = Work / "SHA256SUMS";
  const auto ArchiveFile = Work / Source.ArchiveName;
  const std::string UserAgent =
      neverd::sigs::signatureGitHubUserAgent(VersionString);

  std::string Sums;
  if (!Source.SumsURL.empty()) {
    const auto SumsResult =
        fetchURL(Source.SumsURL, SumsFile, {}, 0, 0, UserAgent);
    if (SumsResult.Status == 200)
      Sums = readFile(SumsFile);
    else
      llvm::errs() << "SHA256SUMS was not available; continuing without it\n";
  } else {
    llvm::errs() << "SHA256SUMS was not available; continuing without it\n";
  }

  if (!confirmSignatureDownload(Source, Yes)) {
    llvm::errs() << "Signature download cancelled\n";
    std::filesystem::remove_all(Work, EC);
    return 1;
  }

  llvm::errs() << "Downloading " << Source.ArchiveURL << "\n";
  neverd::SHA256Stream ArchiveDigest;
  const auto ArchiveResult = fetchURL(
      Source.ArchiveURL, ArchiveFile, reportProgress, SignatureArchiveMaxBytes,
      SignatureArchiveTimeoutSeconds, UserAgent, {}, &ArchiveDigest);
  llvm::errs() << "\n";
  if (ArchiveResult.Status != 200) {
    llvm::WithColor::error()
        << "signature download failed"
        << (ArchiveResult.Error.empty()
                ? (ArchiveResult.Status
                       ? ": HTTP " + std::to_string(ArchiveResult.Status)
                       : "")
                : ": " + ArchiveResult.Error)
        << "\n";
    std::filesystem::remove_all(Work, EC);
    return 1;
  }

  const auto Expected =
      neverd::sigs::expectedSignatureDigest(Sums, Source.ArchiveName);
  if (!Expected.empty()) {
    const auto Actual = neverd::support::sha256StreamHex(ArchiveDigest);
    if (Actual != Expected) {
      llvm::WithColor::error()
          << "signature archive SHA-256 mismatch: expected " << Expected
          << ", got " << Actual << "\n";
      std::filesystem::remove_all(Work, EC);
      return 1;
    }
  }

  std::string Error;
  if (!neverd::sigs::installSignatureArchive(ArchiveFile, Destination, Error)) {
    llvm::WithColor::error() << Error << "\n";
    std::filesystem::remove_all(Work, EC);
    return 1;
  }
  std::filesystem::remove_all(Work, EC);
  llvm::outs() << "Installed signatures in " << neverd::pathToUTF8(Destination)
               << "\n";
  return 0;
}

} // namespace neverd::cli
