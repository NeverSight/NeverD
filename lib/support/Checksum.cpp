//===- Checksum.cpp - SHA-256 hex, SHA256SUMS and user data paths ---------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//

#include "neverd/support/Checksum.h"

#include "neverd/support/FilePath.h"
#include "neverd/support/Limits.h"
#include "neverd/support/SHA256.h"

#include "llvm/ADT/ArrayRef.h"
#include "llvm/ADT/StringRef.h"

#include <array>
#include <cstdint>
#include <cstdlib>
#include <fstream>
#include <system_error>
#include <vector>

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

bool endsWith(std::string_view Text, std::string_view Suffix) {
  return Text.size() >= Suffix.size() &&
         Text.compare(Text.size() - Suffix.size(), Suffix.size(), Suffix) == 0;
}

std::string_view baseName(std::string_view Path) {
  const auto Slash = Path.find_last_of("/\\");
  if (Slash == std::string_view::npos)
    return Path;
  return Path.substr(Slash + 1);
}

bool consumeNightlyMarker(std::string_view &Text) {
  if (Text.size() >= 8 && Text.substr(0, 8) == ".nightly") {
    Text.remove_prefix(8);
    return true;
  }
  if (Text.size() >= 8 && Text.substr(0, 8) == "~nightly") {
    Text.remove_prefix(8);
    return true;
  }
  return false;
}

bool debianNightlyNamesMatch(std::string_view Left, std::string_view Right) {
  while (!Left.empty() && !Right.empty()) {
    const bool LeftMarker = consumeNightlyMarker(Left);
    const bool RightMarker = consumeNightlyMarker(Right);
    if (LeftMarker != RightMarker)
      return false;
    if (LeftMarker)
      continue;
    if (Left.front() != Right.front())
      return false;
    Left.remove_prefix(1);
    Right.remove_prefix(1);
  }
  return Left.empty() && Right.empty();
}

bool sumsNameMatches(std::string_view Listed, std::string_view WantedName,
                     bool WantedDebian) {
  const auto ListedName = baseName(Listed);
  if (ListedName == WantedName)
    return true;
  if (!WantedDebian || !endsWith(ListedName, ".deb"))
    return false;
  return debianNightlyNamesMatch(ListedName, WantedName);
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

std::string sha256StreamHex(SHA256Stream &Stream) {
  return hexDigest(Stream.final());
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

struct Sha256FileWriter::Impl {
  explicit Impl(const std::filesystem::path &Path) : Path(Path) {
    Buffer.resize(limits::support::kSha256WriteBufferBytes);
    Out.rdbuf()->pubsetbuf(Buffer.data(),
                           static_cast<std::streamsize>(Buffer.size()));
    Out.open(Path, std::ios::binary | std::ios::trunc);
    Ok = static_cast<bool>(Out);
  }

  std::filesystem::path Path;
  std::vector<char> Buffer;
  std::ofstream Out;
  SHA256Stream Stream;
  bool Ok = false;
  bool Finished = false;
};

Sha256FileWriter::Sha256FileWriter(const std::filesystem::path &Path)
    : Impl_(std::make_unique<Impl>(Path)) {}

Sha256FileWriter::~Sha256FileWriter() {
  if (Impl_ && !Impl_->Finished)
    abort();
}

bool Sha256FileWriter::ok() const { return Impl_ && Impl_->Ok; }

bool Sha256FileWriter::write(const void *Data, std::size_t Size) {
  if (!Impl_ || !Impl_->Ok || Impl_->Finished)
    return false;
  if (Size == 0)
    return true;
  Impl_->Out.write(static_cast<const char *>(Data),
                   static_cast<std::streamsize>(Size));
  if (!Impl_->Out) {
    Impl_->Ok = false;
    return false;
  }
  Impl_->Stream.update(llvm::ArrayRef<std::uint8_t>(
      static_cast<const std::uint8_t *>(Data), Size));
  return true;
}

std::string Sha256FileWriter::finishHex() {
  if (!Impl_ || Impl_->Finished)
    return {};
  Impl_->Finished = true;
  Impl_->Out.close();
  if (!Impl_->Ok || !Impl_->Out)
    return {};
  return hexDigest(Impl_->Stream.final());
}

void Sha256FileWriter::abort() {
  if (!Impl_)
    return;
  Impl_->Finished = true;
  Impl_->Ok = false;
  Impl_->Out.close();
  std::error_code Error;
  std::filesystem::remove(Impl_->Path, Error);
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
  constexpr std::size_t DigestLength = 64;
  const auto WantedName = baseName(FileName);
  const bool WantedDebian = endsWith(WantedName, ".deb");
  while (!Sums.empty()) {
    const auto LineEnd = Sums.find('\n');
    auto Line = trim(Sums.substr(0, LineEnd));
    if (LineEnd == std::string_view::npos)
      Sums = {};
    else
      Sums.remove_prefix(LineEnd + 1);
    if (Line.empty() || Line.front() == '#')
      continue;
    // A valid SHA-256 digest has exactly 64 hex digits. Reject other
    // record shapes before examining the name, and only validate the full
    // digest for a matching asset.
    if (Line.size() <= DigestLength ||
        (Line[DigestLength] != ' ' && Line[DigestLength] != '\t'))
      continue;
    auto Name = trim(Line.substr(DigestLength));
    if (!Name.empty() && Name.front() == '*')
      Name.remove_prefix(1);
    if (!sumsNameMatches(Name, WantedName, WantedDebian))
      continue;
    const auto Digest = Line.substr(0, DigestLength);
    if (isSha256Hex(Digest))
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
