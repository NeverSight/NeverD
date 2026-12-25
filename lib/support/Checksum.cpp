//===- Checksum.cpp - SHA-256 hex, SHA256SUMS and user data paths ---------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//

#include "neverd/support/Checksum.h"

#include "neverd/support/FilePath.h"
#include "neverd/support/SHA256.h"

#include "llvm/ADT/ArrayRef.h"
#include "llvm/ADT/StringRef.h"

#include <cstdint>
#include <cstdlib>
#include <fstream>

namespace neverd::support {
namespace {

std::string hexDigest(const std::array<std::uint8_t, 32> &Digest) {
  static constexpr char Hex[] = "0123456789abcdef";
  std::string Out(64, '0');
  for (unsigned I = 0; I < 32; ++I) {
    Out[I * 2] = Hex[Digest[I] >> 4];
    Out[I * 2 + 1] = Hex[Digest[I] & 0xf];
  }
  return Out;
}

std::string_view trim(std::string_view Text) {
  while (!Text.empty() &&
         (Text.front() == ' ' || Text.front() == '\t' || Text.front() == '\r'))
    Text.remove_prefix(1);
  while (!Text.empty() &&
         (Text.back() == ' ' || Text.back() == '\t' || Text.back() == '\r'))
    Text.remove_suffix(1);
  return Text;
}

std::string replaceAll(std::string Text, std::string_view From,
                       std::string_view To) {
  if (From.empty())
    return Text;
  std::size_t At = 0;
  while ((At = Text.find(From, At)) != std::string::npos) {
    Text.replace(At, From.size(), To);
    At += To.size();
  }
  return Text;
}

bool endsWith(std::string_view Text, std::string_view Suffix) {
  return Text.size() >= Suffix.size() &&
         Text.compare(Text.size() - Suffix.size(), Suffix.size(), Suffix) == 0;
}

std::string baseName(std::string_view Path) {
  const auto Slash = Path.find_last_of("/\\");
  if (Slash == std::string_view::npos)
    return std::string(Path);
  return std::string(Path.substr(Slash + 1));
}

bool sumsNameMatches(std::string_view Listed, std::string_view Wanted) {
  const auto ListedName = baseName(Listed);
  const auto WantedName = baseName(Wanted);
  if (ListedName == WantedName)
    return true;
  if (!endsWith(ListedName, ".deb") || !endsWith(WantedName, ".deb"))
    return false;
  if (replaceAll(ListedName, ".nightly", "~nightly") ==
      replaceAll(WantedName, ".nightly", "~nightly"))
    return true;
  return replaceAll(ListedName, "~nightly", ".nightly") ==
         replaceAll(WantedName, "~nightly", ".nightly");
}

std::filesystem::path envPath(const char *Name) {
  const char *Value = std::getenv(Name);
  if (!Value || !*Value)
    return {};
  return pathFromUTF8(Value);
}

std::filesystem::path homeDirectory() {
#ifdef _WIN32
  if (auto Home = envPath("USERPROFILE"); !Home.empty())
    return Home;
#endif
  return envPath("HOME");
}

} // namespace

std::string sha256Hex(std::string_view Bytes) {
  return hexDigest(sha256(llvm::ArrayRef<std::uint8_t>(
      reinterpret_cast<const std::uint8_t *>(Bytes.data()), Bytes.size())));
}

std::string sha256FileHex(const std::filesystem::path &Path) {
  std::ifstream In(Path, std::ios::binary);
  if (!In)
    return {};
  SHA256Stream Stream;
  char Buffer[64 * 1024];
  while (In) {
    In.read(Buffer, sizeof(Buffer));
    const auto Got = In.gcount();
    if (Got > 0)
      Stream.update(llvm::StringRef(Buffer, static_cast<std::size_t>(Got)));
  }
  if (!In.eof() && In.fail())
    return {};
  return hexDigest(Stream.final());
}

bool isSha256Hex(std::string_view Text) {
  if (Text.size() != 64)
    return false;
  for (char Char : Text) {
    const bool Digit = Char >= '0' && Char <= '9';
    const bool Lower = Char >= 'a' && Char <= 'f';
    const bool Upper = Char >= 'A' && Char <= 'F';
    if (!Digit && !Lower && !Upper)
      return false;
  }
  return true;
}

std::string lowerSha256Hex(std::string_view Text) {
  std::string Out(Text);
  for (char &Char : Out) {
    if (Char >= 'A' && Char <= 'F')
      Char = static_cast<char>(Char - 'A' + 'a');
  }
  return Out;
}

std::optional<std::string> sha256FromSums(std::string_view Sums,
                                          std::string_view FileName) {
  while (!Sums.empty()) {
    const auto LineEnd = Sums.find('\n');
    auto Line = trim(Sums.substr(0, LineEnd));
    if (LineEnd == std::string_view::npos)
      Sums = {};
    else
      Sums.remove_prefix(LineEnd + 1);
    if (Line.empty() || Line.front() == '#')
      continue;
    const auto Split = Line.find_first_of(" \t");
    if (Split == std::string_view::npos)
      continue;
    const auto Digest = Line.substr(0, Split);
    auto Name = trim(Line.substr(Split));
    if (!Name.empty() && Name.front() == '*')
      Name.remove_prefix(1);
    if (!isSha256Hex(Digest))
      continue;
    if (sumsNameMatches(Name, FileName))
      return lowerSha256Hex(Digest);
  }
  return std::nullopt;
}

std::filesystem::path userNeverDDataDirectory() {
#ifdef __APPLE__
  const auto Home = homeDirectory();
  if (Home.empty())
    return {};
  return Home / "Library" / "Application Support" / "NeverD";
#elif defined(_WIN32)
  if (auto Local = envPath("LOCALAPPDATA"); !Local.empty())
    return Local / "NeverD";
  const auto Home = homeDirectory();
  if (Home.empty())
    return {};
  return Home / "AppData" / "Local" / "NeverD";
#else
  if (auto Xdg = envPath("XDG_DATA_HOME"); !Xdg.empty())
    return Xdg / "NeverD";
  const auto Home = homeDirectory();
  if (Home.empty())
    return {};
  return Home / ".local" / "share" / "NeverD";
#endif
}

std::string envOr(const char *Name, std::string Fallback) {
  if (const char *Value = std::getenv(Name); Value && *Value)
    return Value;
  return Fallback;
}

std::string defaultGitHubReleasesAPIURL() {
  return "https://api.github.com/repos/NeverSight/NeverD/releases?per_page=20";
}

} // namespace neverd::support
