//===- ReleaseVersion.cpp - Parse and compare NeverD releases -------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//

#include "neverd/ReleaseIdentity.h"
#include "neverd/support/Checksum.h"
#include "neverd/update/Update.h"

#include <cctype>
#include <cstdint>

namespace neverd::update {
namespace {

bool parseUnsigned(std::string_view Text, unsigned &Value) {
  if (Text.empty())
    return false;
  unsigned Result = 0;
  for (char Char : Text) {
    if (!std::isdigit(static_cast<unsigned char>(Char)))
      return false;
    const unsigned Digit = static_cast<unsigned>(Char - '0');
    if (Result > (UINT32_MAX - Digit) / 10)
      return false;
    Result = Result * 10 + Digit;
  }
  Value = Result;
  return true;
}

std::string_view stripV(std::string_view Text) {
  if (!Text.empty() && (Text.front() == 'v' || Text.front() == 'V'))
    return Text.substr(1);
  return Text;
}

} // namespace

std::optional<ReleaseVersion> parseReleaseId(std::string_view Text) {
  Text = stripV(Text);
  if (Text.empty())
    return std::nullopt;

  ReleaseVersion Version;
  Version.ReleaseId = std::string(Text);

  const auto Nightly = Text.find("-nightly.");
  std::string_view Base = Text;
  if (Nightly != std::string_view::npos) {
    Base = Text.substr(0, Nightly);
    const auto Date = Text.substr(Nightly + 9);
    if (Date.size() != 8 || !parseUnsigned(Date, Version.NightlyDate))
      return std::nullopt;
    Version.Nightly = true;
  } else if (Text.find('-') != std::string_view::npos) {
    return std::nullopt;
  }

  const auto First = Base.find('.');
  if (First == std::string_view::npos)
    return std::nullopt;
  const auto Second = Base.find('.', First + 1);
  if (Second == std::string_view::npos)
    return std::nullopt;
  if (Base.find('.', Second + 1) != std::string_view::npos)
    return std::nullopt;
  if (!parseUnsigned(Base.substr(0, First), Version.Major) ||
      !parseUnsigned(Base.substr(First + 1, Second - First - 1),
                     Version.Minor) ||
      !parseUnsigned(Base.substr(Second + 1), Version.Patch))
    return std::nullopt;
  return Version;
}

int compareRelease(const ReleaseVersion &Left, const ReleaseVersion &Right) {
  if (Left.Major != Right.Major)
    return Left.Major < Right.Major ? -1 : 1;
  if (Left.Minor != Right.Minor)
    return Left.Minor < Right.Minor ? -1 : 1;
  if (Left.Patch != Right.Patch)
    return Left.Patch < Right.Patch ? -1 : 1;
  if (Left.Nightly != Right.Nightly)
    return Left.Nightly ? -1 : 1;
  if (Left.Nightly && Left.NightlyDate != Right.NightlyDate)
    return Left.NightlyDate < Right.NightlyDate ? -1 : 1;
  if (Left.GitCommit != Right.GitCommit) {
    if (Left.GitCommit.empty() || Right.GitCommit.empty() ||
        Left.GitCommit == "unknown" || Right.GitCommit == "unknown")
      return 0;
    return Left.GitCommit < Right.GitCommit ? -1 : 1;
  }
  return 0;
}

bool isNewerRelease(const ReleaseVersion &Installed,
                    const ReleaseVersion &Available) {
  if (Available.ReleaseId == Installed.ReleaseId) {
    if (Installed.GitCommit.empty() || Available.GitCommit.empty() ||
        Installed.GitCommit == "unknown" || Available.GitCommit == "unknown")
      return false;
    return Installed.GitCommit != Available.GitCommit;
  }
  return compareRelease(Available, Installed) > 0;
}

Channel parseChannel(std::string_view Text) {
  if (Text == "nightly")
    return Channel::Nightly;
  return Channel::Stable;
}

std::string_view channelName(Channel Value) {
  return Value == Channel::Nightly ? "nightly" : "stable";
}

Channel defaultChannel(std::string_view InstalledChannel) {
  return InstalledChannel == "nightly" ? Channel::Nightly : Channel::Stable;
}

Channel selectedChannel(std::string_view Override) {
  if (Override == "nightly" || Override == "stable")
    return parseChannel(Override);
  const auto Env = support::envOr("NEVERD_UPDATE_CHANNEL", {});
  if (Env == "nightly" || Env == "stable")
    return parseChannel(Env);
  return defaultChannel(neverd::ReleaseChannel);
}

std::optional<ReleaseVersion> installedRelease() {
  auto Version = parseReleaseId(neverd::ReleaseId);
  if (!Version)
    return std::nullopt;
  Version->GitCommit = neverd::GitCommit;
  return Version;
}

} // namespace neverd::update
