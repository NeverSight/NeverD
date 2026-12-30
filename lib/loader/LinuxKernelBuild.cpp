//===- LinuxKernelBuild.cpp - Linked Linux build identity ----------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// init/version-timestamp.c emits both linux_banner and init_uts_ns.
/// init/version.c may also leave their weak, provisional copies in the
/// image. Do not infer a build identity from a version-looking string.
//===----------------------------------------------------------------------===//

#include "neverd/loader/LinuxKernelBuild.h"

#include "LinuxKernelData.h"

#include "neverd/Limits.h"
#include "neverd/loader/Limits.h"
#include "neverd/loader/LinuxKernelTypes.h"

#include "llvm/ADT/STLExtras.h"
#include "llvm/ADT/SmallVector.h"
#include "llvm/ADT/StringExtras.h"
#include "llvm/Support/JSON.h"

#include <array>

namespace neverd {
namespace {
constexpr llvm::StringLiteral Prefix = "Linux version ";
constexpr size_t Width = 65; // __NEW_UTS_LEN + terminator
using UTS = std::array<llvm::StringRef, 6>;

bool matchMachine(Arch A, llvm::StringRef Machine) {
  return (A == Arch::X64 && Machine == "x86_64") ||
         (A == Arch::X86 && Machine == "i386") ||
         (A == Arch::AArch64 && Machine == "aarch64");
}

// https://source.android.com/docs/core/architecture/kernel/gki-versioning
// Only the complete release form supplies a KMI generation. In particular a
// vendor string containing the word "android" supplies no Android label.
void parseAndroidLabels(LinuxKernelBuild &Build) {
  llvm::StringRef R(Build.Release);
  unsigned Major, Minor, Patch, Android, Generation;
  if (R.consumeInteger(10, Major) || !R.consume_front(".") ||
      R.consumeInteger(10, Minor) || !R.consume_front(".") ||
      R.consumeInteger(10, Patch) || !R.consume_front("-android") ||
      R.consumeInteger(10, Android) || !R.consume_front("-") ||
      R.consumeInteger(10, Generation) ||
      (!R.empty() && (!R.consume_front("-") || R.empty())))
    return;
  auto Line = std::to_string(Major) + "." + std::to_string(Minor);
  auto Platform = "android" + std::to_string(Android);
  Build.AndroidBranch = Platform + "-" + Line;
  Build.KMIVersion = Line + "-" + Platform + "-" + std::to_string(Generation);
}

bool readUTS(llvm::StringRef Bytes, Arch A, UTS &Fields) {
  if (Bytes.size() < Fields.size() * Width)
    return false;
  for (auto &Value : Fields) {
    const auto Data = Bytes.take_front(Width);
    Bytes = Bytes.drop_front(Width);
    const auto N = Data.find('\0');
    if (N == Data.npos || !Data.drop_front(N).trim('\0').empty())
      return false;
    Value = Data.take_front(N);
    if (!llvm::json::isUTF8(Value) ||
        llvm::any_of(Value, [](unsigned char C) { return C < 32 || C == 127; }))
      return false;
  }
  const auto Release = Fields[2], Version = Fields[3];
  return Fields[0] == "Linux" && matchMachine(A, Fields[4]) &&
         !Release.empty() && llvm::isDigit(Release.front()) &&
         !Release.contains(' ') && Version.size() >= 2 &&
         Version.front() == '#' && llvm::isDigit(Version[1]) &&
         !Version.ends_with(" ");
}

bool matches(llvm::StringRef Banner, const UTS &Fields) {
  if (!Banner.consume_front(Fields[2]) || !Banner.consume_front(" ("))
    return false;
  // A distribution may append a parenthesized package version after
  // UTS_VERSION. Do not accept a short prefix of another build counter.
  const auto At = Banner.rfind(") #");
  if (At == Banner.npos)
    return false;
  Banner = Banner.drop_front(At + 2);
  return Banner.consume_front(Fields[3]) &&
         (Banner.empty() ||
          (Banner.starts_with(" (") && Banner.ends_with(")")));
}

// fs/proc/version.c uses linux_proc_banner and the *initial* UTS fields
// for our snapshot. A distribution suffix on linux_banner need not appear
// in that format. Never pass guest bytes to a printf implementation.
std::string procVersion(llvm::StringRef Constants,
                        llvm::ArrayRef<llvm::StringRef> Banners,
                        const UTS &Fields) {
  constexpr llvm::StringLiteral Format = "%s version %s (";
  std::string Result;
  unsigned Candidates = 0;
  for (auto At = Constants.find(Format); At != Constants.npos;
       At = Constants.find(Format, At + Format.size())) {
    if (++Candidates > limits::loader::kMaxLinuxBuildBanners)
      return {};
    auto Middle =
        Constants.substr(At + Format.size(), limits::kMaxStringScanLen);
    const auto End = Middle.find('\0');
    if (End == Middle.npos)
      continue;
    Middle = Middle.take_front(End);
    if (!Middle.consume_back(") %s\n") || Middle.empty() ||
        Middle.contains('%') || !llvm::json::isUTF8(Middle) ||
        llvm::any_of(Middle,
                     [](unsigned char C) { return C < 32 || C == 127; }))
      continue;
    const auto Line = (Fields[2] + " (" + Middle + ") " + Fields[3]).str();
    if (!llvm::any_of(Banners, [&](auto B) {
          return B.starts_with(Line) && matches(B, Fields);
        }))
      continue;
    if (!Result.empty() && Result != Line)
      return {};
    Result = Line;
  }
  return Result.empty() ? std::string() : (Prefix + Result + "\n").str();
}
} // namespace

std::optional<LinuxKernelBuild> readLinuxKernelBuild(const BinaryImage &Image) {
  if (Image.IsRelocatable ||
      (!Image.LinuxContainer && !isLinuxKernelTypeImage(Image)))
    return std::nullopt;
  const auto Raw = llvm::toStringRef(Image.Raw);
  llvm::StringRef Constants, Data;
  if (Image.isELF()) {
    for (const auto &S : Image.Sections) {
      const bool Writable = S.Name == ".data";
      if ((!Writable && S.Name != ".rodata") ||
          !linux_loader::mappedData(Image, S, Writable))
        continue;
      auto &Region = Writable ? Data : Constants;
      if (!Region.empty())
        return std::nullopt;
      Region = Raw.substr(S.FileOff, S.FileSz);
    }
  } else if (Image.Arch == Arch::AArch64) {
    Constants = Data = linux_loader::flatData(Image);
  }
  if (Constants.empty() || Data.empty() ||
      Constants.size() > limits::loader::kMaxLinuxBootKernelBytes ||
      Data.size() > limits::loader::kMaxLinuxBootKernelBytes)
    return std::nullopt;

  const auto AllConstants = Constants;
  std::optional<va_t> Address;
  for (const auto &S : Image.Symbols) {
    if (S.Name != "linux_banner" || S.IsFunc || S.IsSection)
      continue;
    if (Address && S.Addr != *Address)
      return std::nullopt;
    Address = S.Addr;
  }
  if (Address) {
    const auto *Seg = Image.getSegmentFor(*Address);
    if (!Seg || *Address - Seg->VA >= Seg->FileSz ||
        Seg->FileOff > Raw.size() ||
        *Address - Seg->VA >= Raw.size() - Seg->FileOff)
      return std::nullopt;
    const size_t At = Seg->FileOff + (*Address - Seg->VA);
    const size_t Base = Constants.data() - Raw.data();
    if (At < Base || At - Base >= Constants.size())
      return std::nullopt;
    Constants = Constants.drop_front(At - Base);
    if (!Constants.starts_with(Prefix))
      return std::nullopt;
  }

  llvm::SmallVector<llvm::StringRef, 2> Banners;
  for (auto At = Constants.find(Prefix); At != Constants.npos;
       At = Constants.find(Prefix, At + Prefix.size())) {
    const auto Text =
        Constants.substr(At + Prefix.size(), limits::kMaxStringScanLen);
    if (!Text.empty() && llvm::isDigit(Text.front())) {
      if (Banners.size() == limits::loader::kMaxLinuxBuildBanners)
        return std::nullopt;
      const auto End = Text.find('\0');
      if (End && End != Text.npos && Text[End - 1] == '\n')
        Banners.push_back(Text.take_front(End - 1));
    }
    if (Address)
      break;
  }
  if (Banners.empty())
    return std::nullopt;

  constexpr auto Start = llvm::StringLiteral::withInnerNUL("Linux\0");
  std::optional<UTS> Matched;
  for (auto At = Data.find(Start); At != Data.npos;
       At = Data.find(Start, At + Start.size())) {
    UTS Fields;
    if (!readUTS(Data.drop_front(At), Image.Arch, Fields) ||
        !llvm::any_of(Banners, [&](auto B) { return matches(B, Fields); }))
      continue;
    if (Matched && *Matched != Fields)
      return std::nullopt;
    Matched = Fields;
  }
  if (!Matched)
    return std::nullopt;
  const auto &Fields = *Matched;
  LinuxKernelBuild Build{Fields[1].str(),
                         Fields[2].str(),
                         Fields[3].str(),
                         Fields[4].str(),
                         Fields[5].str(),
                         {},
                         {},
                         procVersion(AllConstants, Banners, Fields)};
  parseAndroidLabels(Build);
  return Build;
}
} // namespace neverd
