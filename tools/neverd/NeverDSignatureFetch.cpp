//===- NeverDSignatureFetch.cpp - Download the signature library ----------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//

#include "NeverDSignatureFetch.h"

#include "NeverDSymbolDownload.h"

#include "neverd/Common.h"
#include "neverd/sigs/SignatureInstall.h"
#include "neverd/support/FilePath.h"

#include "llvm/Support/SHA256.h"
#include "llvm/Support/WithColor.h"
#include "llvm/Support/raw_ostream.h"

#include <fstream>
#include <string>
#include <vector>

namespace neverd::cli {
namespace {

constexpr long long SignatureArchiveMaxBytes = 8LL * 1024 * 1024 * 1024;
constexpr long SignatureArchiveTimeoutSeconds = 4 * 60 * 60;

std::string fileSHA256(const std::filesystem::path &Path) {
  std::ifstream In(Path, std::ios::binary);
  if (!In)
    return {};
  llvm::SHA256 Hash;
  std::vector<char> Buffer(64 * 1024);
  while (In) {
    In.read(Buffer.data(), static_cast<std::streamsize>(Buffer.size()));
    const auto Got = In.gcount();
    if (Got > 0)
      Hash.update(llvm::ArrayRef<uint8_t>(
          reinterpret_cast<const uint8_t *>(Buffer.data()),
          static_cast<size_t>(Got)));
  }
  return llvm::toHex(Hash.final(), true);
}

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

} // namespace

int runSigFetch() { return fetchSignatureLibrary(); }

int fetchSignatureLibrary() {
  const auto Destination = neverd::sigs::signatureInstallDirectory();
  if (Destination.empty()) {
    llvm::WithColor::error() << "cannot resolve the user signature directory\n";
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

  const std::string ArchiveName =
      neverd::sigs::signatureArchiveName(VersionString);
  const std::string ArchiveURL =
      neverd::sigs::signatureArchiveURL(VersionString);
  const std::string SumsURL = neverd::sigs::signatureSumsURL(VersionString);
  const auto Work = Destination.parent_path() / "signature-download";
  std::filesystem::create_directories(Work, EC);
  const auto SumsFile = Work / "SHA256SUMS";
  const auto ArchiveFile = Work / ArchiveName;

  std::string Sums;
  const auto SumsResult = fetchURL(SumsURL, SumsFile, {});
  if (SumsResult.Status == 200)
    Sums = readFile(SumsFile);
  else
    llvm::errs() << "SHA256SUMS was not available; continuing without it\n";

  llvm::errs() << "Downloading " << ArchiveURL << "\n";
  const auto ArchiveResult =
      fetchURL(ArchiveURL, ArchiveFile, reportProgress,
               SignatureArchiveMaxBytes, SignatureArchiveTimeoutSeconds);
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
      neverd::sigs::expectedSignatureDigest(Sums, ArchiveName);
  if (!Expected.empty()) {
    const auto Actual = fileSHA256(ArchiveFile);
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
  llvm::outs() << "Installed signatures in "
               << neverd::pathToUTF8(Destination) << "\n";
  return 0;
}

} // namespace neverd::cli
