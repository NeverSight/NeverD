//===- UnrealBuildIdentity.cpp - Static Unreal Engine build ID ------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// Static Engine Build Identity detection for Unreal Engine 4/5 PE, ELF and
/// Mach-O binaries.
///
/// Cascade architecture inspired by trumank/patternsleuth (MIT OR Apache-2.0),
/// reimplemented cleanly in C++ to preserve patch, changelist, branch, source
/// locations, official release lookup, and adjacent Build.version cross-checks.
///
//===----------------------------------------------------------------------===//

#include "neverd/object/UnrealBuildIdentity.h"
#include "neverd/object/Limits.h"

#include "llvm/ADT/SmallVector.h"
#include "llvm/ADT/StringExtras.h"
#include "llvm/Support/Endian.h"
#include "llvm/Support/MemoryBuffer.h"

#include <algorithm>
#include <cctype>
#include <cstring>
#include <limits>
#include <sstream>
#include <system_error>

using namespace llvm;

namespace neverd::object {
namespace {

#include "UnrealReleaseTable.inc"

constexpr size_t kMaxScannedStringChars = 192;
constexpr uint16_t kMaxPatchVersion = 30;

bool isPlausibleUnrealVersion(uint16_t Major, uint16_t Minor) {
  if (Major == 4)
    return Minor <= 27;
  if (Major >= 5 && Major <= 9)
    return Minor <= 99;
  return false;
}

/// Match standard UE release branch prefixes:
///   "++UE<4..9>+Release-" or "++depot+UE4-Releases+"
bool matchReleaseBranchPrefix(StringRef Text, uint16_t &ExpectedMajor,
                              size_t &PrefixLen) {
  if (Text.starts_with("++depot+UE4-Releases+")) {
    ExpectedMajor = 4;
    PrefixLen = std::strlen("++depot+UE4-Releases+");
    return true;
  }
  // "++UE<digit>+Release-" (14 chars)
  if (Text.size() >= 14 && Text.starts_with("++UE") &&
      Text[4] >= '4' && Text[4] <= '9' &&
      Text.substr(5, 9) == "+Release-") {
    ExpectedMajor = static_cast<uint16_t>(Text[4] - '0');
    PrefixLen = 14;
    return true;
  }
  return false;
}

bool isPlausibleChangelist(uint32_t CL) {
  return CL >= 100000u && CL <= 120000000u;
}

bool isPlausibleStoreVersion(uint16_t Major, uint16_t Minor) {
  if (Major == 4)
    return Minor <= 27;
  if (Major == 5)
    return Minor <= 20;
  if (Major == 6)
    return Minor <= 10;
  return false;
}

bool isASCIIPrintable(uint8_t C) { return C >= 0x20 && C <= 0x7E; }

bool isDigit(char C) { return C >= '0' && C <= '9'; }

bool isAlphaNum(char C) {
  return (C >= '0' && C <= '9') || (C >= 'a' && C <= 'z') ||
         (C >= 'A' && C <= 'Z');
}

bool parseU16(StringRef S, uint16_t &Out) {
  if (S.empty() || S.size() > 5)
    return false;
  uint32_t Value = 0;
  for (char C : S) {
    if (!isDigit(C))
      return false;
    Value = Value * 10 + static_cast<uint32_t>(C - '0');
    if (Value > std::numeric_limits<uint16_t>::max())
      return false;
  }
  Out = static_cast<uint16_t>(Value);
  return true;
}

bool parseU32(StringRef S, uint32_t &Out) {
  if (S.empty() || S.size() > 10)
    return false;
  uint64_t Value = 0;
  for (char C : S) {
    if (!isDigit(C))
      return false;
    Value = Value * 10 + static_cast<uint64_t>(C - '0');
    if (Value > std::numeric_limits<uint32_t>::max())
      return false;
  }
  Out = static_cast<uint32_t>(Value);
  return true;
}

std::string hexU64(uint64_t Value) {
  return "0x" + llvm::utohexstr(Value, /*LowerCase=*/true);
}

/// Extract canonical branch prefix if the branch string identifies a standard
/// UE4/UE5 release branch (e.g. "++UE5+Release-5.6", "++UE4+Release-4.27",
/// "++depot+UE4-Releases+4.22").
std::string canonicalizeBranch(StringRef Branch) {
  // Trim trailing -CL-... or Plus suffix for canonical comparison.
  uint16_t ExpectedMajor = 0;
  size_t PrefixLen = 0;
  if (matchReleaseBranchPrefix(Branch, ExpectedMajor, PrefixLen)) {
    (void)ExpectedMajor;
    StringRef Tail = Branch.drop_front(PrefixLen);
    size_t I = 0;
    while (I < Tail.size() && isDigit(Tail[I]))
      ++I;
    if (I > 0 && I < Tail.size() && Tail[I] == '.') {
      ++I;
      size_t MinorStart = I;
      while (I < Tail.size() && isDigit(Tail[I]))
        ++I;
      if (I > MinorStart)
        return Branch.take_front(PrefixLen + I).str();
    }
  }
  return Branch.str();
}

/// Parse a branch string like "++UE5+Release-5.6", "++UE5+Release-5.6-CL-44394996",
/// "++UE4+Release-4.27", or "++depot+UE4-Releases+4.22".
bool parseBranchString(StringRef Text, UnrealEngineVersion &Out) {
  uint16_t ExpectedMajor = 0;
  size_t PrefixLen = 0;
  if (!matchReleaseBranchPrefix(Text, ExpectedMajor, PrefixLen))
    return false;

  StringRef Tail = Text.drop_front(PrefixLen);
  size_t MajEnd = 0;
  while (MajEnd < Tail.size() && isDigit(Tail[MajEnd]))
    ++MajEnd;
  if (MajEnd == 0 || MajEnd >= Tail.size() || Tail[MajEnd] != '.')
    return false;
  size_t MinStart = MajEnd + 1;
  size_t MinEnd = MinStart;
  while (MinEnd < Tail.size() && isDigit(Tail[MinEnd]))
    ++MinEnd;
  if (MinEnd == MinStart)
    return false;

  uint16_t Major = 0, Minor = 0;
  if (!parseU16(Tail.take_front(MajEnd), Major) ||
      !parseU16(Tail.slice(MinStart, MinEnd), Minor))
    return false;
  if (Major != ExpectedMajor || !isPlausibleUnrealVersion(Major, Minor))
    return false;

  Out = {};
  Out.Major = Major;
  Out.Minor = Minor;
  Out.Branch = Text.take_front(PrefixLen + MinEnd).str();

  StringRef Rest = Tail.drop_front(MinEnd);
  if (Rest.consume_front("-CL-")) {
    size_t CLEnd = 0;
    while (CLEnd < Rest.size() && isDigit(Rest[CLEnd]))
      ++CLEnd;
    uint32_t CL = 0;
    if (CLEnd > 0 && parseU32(Rest.take_front(CLEnd), CL) &&
        isPlausibleChangelist(CL))
      Out.Changelist = CL;
  }
  return true;
}

/// Parse a full UE version string such as:
///   "5.6.1-44394996+++UE5+Release-5.6"
///   "4.27.2-18319896+++UE4+Release-4.27"
///   "4.22.3-7053642+++depot+UE4-Releases+4.22"
///   "5.4.4-0+++UE5+Release-5.4" (zero CL kept as unspecified)
///   "5.3.2-++UE5+Release-5.3-CL-29314046"
bool parseFullVersionString(StringRef Text, UnrealEngineVersion &Out,
                            std::string *InternalConflict = nullptr) {
  auto [MajStr, Rest1] = Text.split('.');
  if (Rest1.empty())
    return false;
  auto [MinStr, Rest2] = Rest1.split('.');
  if (Rest2.empty())
    return false;
  auto [PatchStr, BuildPart] = Rest2.split('-');
  if (BuildPart.empty())
    return false;

  uint16_t Major = 0, Minor = 0, Patch = 0;
  if (!parseU16(MajStr, Major) || !parseU16(MinStr, Minor) ||
      !parseU16(PatchStr, Patch))
    return false;
  if (!isPlausibleUnrealVersion(Major, Minor) || Patch > kMaxPatchVersion)
    return false;

  Out = {};
  Out.Major = Major;
  Out.Minor = Minor;
  Out.Patch = Patch;

  // Format A: "<changelist>+<branch>" (e.g. "44394996+++UE5+Release-5.6")
  size_t PlusPos = BuildPart.find('+');
  if (PlusPos != StringRef::npos && PlusPos > 0) {
    StringRef CLStr = BuildPart.take_front(PlusPos);
    uint32_t CL = 0;
    if (parseU32(CLStr, CL)) {
      if (CL > 0) {
        if (!isPlausibleChangelist(CL))
          return false;
        Out.Changelist = CL;
      }
      StringRef BranchPart = BuildPart.drop_front(PlusPos + 1);
      if (BranchPart.empty())
        return false;
      // Validate internal branch series consistency if it's a standard branch.
      UnrealEngineVersion BranchVer;
      if (parseBranchString(BranchPart, BranchVer)) {
        Out.Branch = BranchVer.Branch;
        if (BranchVer.Major != Major || BranchVer.Minor != Minor) {
          if (InternalConflict) {
            *InternalConflict = "Full version string series " +
                                std::to_string(Major) + "." +
                                std::to_string(Minor) +
                                " disagrees with embedded branch " +
                                BranchVer.Branch;
          }
        }
      } else if (BranchPart.starts_with("++") || BranchPart == "UE4" ||
                 BranchPart == "UE5" || BranchPart == "UE6" ||
                 BranchPart.starts_with("UE4-") ||
                 BranchPart.starts_with("UE5-")) {
        // Custom/licensee branch like "++MyGame+Main" or early UE4 "+UE4".
        size_t End = 0;
        while (End < BranchPart.size() && !std::isspace(static_cast<unsigned char>(BranchPart[End])))
          ++End;
        Out.Branch = BranchPart.take_front(End).str();
      } else {
        return false;
      }
      return true;
    }
  }

  // Format B: "<branch>-CL-<changelist>"
  size_t CLPos = BuildPart.find("-CL-");
  if (CLPos != StringRef::npos) {
    StringRef BranchPart = BuildPart.take_front(CLPos);
    StringRef CLTail = BuildPart.drop_front(CLPos + 4);
    size_t CLEnd = 0;
    while (CLEnd < CLTail.size() && isDigit(CLTail[CLEnd]))
      ++CLEnd;
    uint32_t CL = 0;
    if (CLEnd > 0 && parseU32(CLTail.take_front(CLEnd), CL)) {
      if (CL > 0 && !isPlausibleChangelist(CL))
        return false;
      if (CL > 0)
        Out.Changelist = CL;
    }
    UnrealEngineVersion BranchVer;
    if (parseBranchString(BranchPart, BranchVer)) {
      Out.Branch = BranchVer.Branch;
      if ((BranchVer.Major != Major || BranchVer.Minor != Minor) &&
          InternalConflict) {
        *InternalConflict = "Full version string series " +
                            std::to_string(Major) + "." +
                            std::to_string(Minor) +
                            " disagrees with embedded branch " +
                            BranchVer.Branch;
      }
      return true;
    }
    if (BranchPart.starts_with("++")) {
      Out.Branch = BranchPart.str();
      return true;
    }
  }

  return false;
}

bool isValidBuildDate(StringRef Text) {
  static constexpr StringLiteral kMonths[] = {"Jan", "Feb", "Mar", "Apr",
                                              "May", "Jun", "Jul", "Aug",
                                              "Sep", "Oct", "Nov", "Dec"};
  if (Text.size() < 9 || Text.size() > 32)
    return false;
  StringRef Month = Text.take_front(3);
  if (!llvm::is_contained(kMonths, Month))
    return false;
  if (Text.size() < 4 || Text[3] != ' ')
    return false;
  StringRef Rest = Text.drop_front(4).ltrim(' ');
  size_t DayEnd = 0;
  while (DayEnd < Rest.size() && isDigit(Rest[DayEnd]))
    ++DayEnd;
  uint16_t Day = 0;
  if (DayEnd == 0 || !parseU16(Rest.take_front(DayEnd), Day) || Day < 1 ||
      Day > 31)
    return false;
  Rest = Rest.drop_front(DayEnd).ltrim(' ');
  size_t YearEnd = 0;
  while (YearEnd < Rest.size() && isDigit(Rest[YearEnd]))
    ++YearEnd;
  uint16_t Year = 0;
  if (YearEnd != 4 || !parseU16(Rest.take_front(YearEnd), Year) ||
      Year < 2014 || Year > 2099)
    return false;
  return true;
}

/// Read an ASCII or UTF-16LE string from Bytes starting at LocalOffset.
std::optional<std::string> readUTF16LEString(ArrayRef<uint8_t> Bytes,
                                             size_t LocalOffset,
                                             size_t *OutByteLen = nullptr) {
  if (LocalOffset + 2 > Bytes.size())
    return std::nullopt;
  std::string Out;
  size_t Pos = LocalOffset;
  while (Pos + 1 < Bytes.size() && Out.size() < kMaxScannedStringChars) {
    uint8_t Lo = Bytes[Pos];
    uint8_t Hi = Bytes[Pos + 1];
    if (Lo == 0 && Hi == 0)
      break;
    if (Hi != 0 || !isASCIIPrintable(Lo))
      return std::nullopt;
    Out.push_back(static_cast<char>(Lo));
    Pos += 2;
  }
  if (Out.empty())
    return std::nullopt;
  if (OutByteLen)
    *OutByteLen = Pos - LocalOffset;
  return Out;
}

std::optional<std::string> readASCIIString(ArrayRef<uint8_t> Bytes,
                                           size_t LocalOffset,
                                           size_t *OutByteLen = nullptr) {
  if (LocalOffset >= Bytes.size())
    return std::nullopt;
  std::string Out;
  size_t Pos = LocalOffset;
  while (Pos < Bytes.size() && Out.size() < kMaxScannedStringChars) {
    uint8_t C = Bytes[Pos];
    if (C == 0)
      break;
    if (!isASCIIPrintable(C))
      return std::nullopt;
    Out.push_back(static_cast<char>(C));
    ++Pos;
  }
  if (Out.empty())
    return std::nullopt;
  if (OutByteLen)
    *OutByteLen = Pos - LocalOffset;
  return Out;
}

std::optional<std::string> readStringAtVA(ArrayRef<UnrealSectionView> Sections,
                                          uint64_t VA) {
  for (const auto &Sec : Sections) {
    if (Sec.Bytes.empty() || VA < Sec.VirtualAddress)
      continue;
    const uint64_t Delta = VA - Sec.VirtualAddress;
    if (Delta >= Sec.Bytes.size())
      continue;
    const size_t Off = static_cast<size_t>(Delta);
    // Prefer UTF-16LE when byte[1] == 0 and byte[0] is printable ASCII.
    if (Off + 1 < Sec.Bytes.size() && isASCIIPrintable(Sec.Bytes[Off]) &&
        Sec.Bytes[Off + 1] == 0) {
      if (auto Wide = readUTF16LEString(Sec.Bytes, Off))
        return Wide;
    }
    if (auto Narrow = readASCIIString(Sec.Bytes, Off))
      return Narrow;
  }
  return std::nullopt;
}

struct ByteSpan {
  uint64_t Start = 0;
  uint64_t End = 0;
};

bool overlapsAny(const SmallVectorImpl<ByteSpan> &Spans, uint64_t Offset) {
  for (const auto &S : Spans)
    if (Offset >= S.Start && Offset < S.End)
      return true;
  return false;
}

void scanFullVersionStrings(const UnrealSectionView &Sec,
                            std::vector<UnrealEvidence> &OutEvidence,
                            std::vector<std::string> &InternalConflicts,
                            SmallVectorImpl<ByteSpan> &CapturedSpans) {
  const ArrayRef<uint8_t> B = Sec.Bytes;
  const size_t N = B.size();

  // 1. UTF-16LE scan: look for '4' or '5' followed by '.' in UTF-16LE.
  for (size_t I = 0; I + 16 <= N; ++I) {
    if (B[I] < '4' || B[I] > '9' || B[I + 1] != 0)
      continue;
    if (B[I + 2] != '.' || B[I + 3] != 0)
      continue;
    // Preceded by NUL/non-alphanumeric boundary if not at start.
    if (I >= 2) {
      if (B[I - 1] == 0 && isAlphaNum(static_cast<char>(B[I - 2])))
        continue;
    }
    size_t ByteLen = 0;
    auto Text = readUTF16LEString(B, I, &ByteLen);
    if (!Text)
      continue;
    UnrealEngineVersion Ver;
    std::string Conflict;
    if (!parseFullVersionString(*Text, Ver, &Conflict))
      continue;
    if (!Conflict.empty())
      InternalConflicts.push_back(std::move(Conflict));
    UnrealEvidence Ev;
    Ev.Kind = UnrealEvidenceKind::FullVersionStringUTF16;
    Ev.Version = std::move(Ver);
    Ev.Offset = Sec.FileOffset + I;
    Ev.Address = Sec.VirtualAddress + I;
    Ev.HasAddress = Sec.VirtualAddress != 0;
    Ev.RawText = std::move(*Text);
    OutEvidence.push_back(std::move(Ev));
    CapturedSpans.push_back({Sec.FileOffset + I, Sec.FileOffset + I + ByteLen});
    I += ByteLen;
  }

  // 2. ASCII scan: look for '4' or '5' followed by '.' followed by digit.
  for (size_t I = 0; I + 10 <= N; ++I) {
    if (B[I] < '4' || B[I] > '9')
      continue;
    if (B[I + 1] != '.' || !isDigit(static_cast<char>(B[I + 2])))
      continue;
    if (I > 0 && isAlphaNum(static_cast<char>(B[I - 1])))
      continue;
    if (overlapsAny(CapturedSpans, Sec.FileOffset + I))
      continue;
    size_t ByteLen = 0;
    auto Text = readASCIIString(B, I, &ByteLen);
    if (!Text)
      continue;
    UnrealEngineVersion Ver;
    std::string Conflict;
    if (!parseFullVersionString(*Text, Ver, &Conflict))
      continue;
    if (!Conflict.empty())
      InternalConflicts.push_back(std::move(Conflict));
    UnrealEvidence Ev;
    Ev.Kind = UnrealEvidenceKind::FullVersionStringASCII;
    Ev.Version = std::move(Ver);
    Ev.Offset = Sec.FileOffset + I;
    Ev.Address = Sec.VirtualAddress + I;
    Ev.HasAddress = Sec.VirtualAddress != 0;
    Ev.RawText = std::move(*Text);
    OutEvidence.push_back(std::move(Ev));
    CapturedSpans.push_back({Sec.FileOffset + I, Sec.FileOffset + I + ByteLen});
    I += ByteLen;
  }
}

void scanBranchStrings(const UnrealSectionView &Sec,
                       const SmallVectorImpl<ByteSpan> &CapturedSpans,
                       std::vector<UnrealEvidence> &OutEvidence) {
  const ArrayRef<uint8_t> B = Sec.Bytes;
  const size_t N = B.size();

  // UTF-16LE branch strings.
  for (size_t I = 0; I + 28 <= N; ++I) {
    if (B[I] != '+' || B[I + 1] != 0 || B[I + 2] != '+' || B[I + 3] != 0)
      continue;
    if (overlapsAny(CapturedSpans, Sec.FileOffset + I))
      continue;
    size_t ByteLen = 0;
    auto Text = readUTF16LEString(B, I, &ByteLen);
    if (!Text)
      continue;
    uint16_t ExpMaj = 0;
    size_t PrefLen = 0;
    if (!matchReleaseBranchPrefix(*Text, ExpMaj, PrefLen))
      continue;
    UnrealEngineVersion Ver;
    if (!parseBranchString(*Text, Ver))
      continue;
    UnrealEvidence Ev;
    Ev.Kind = UnrealEvidenceKind::BranchStringUTF16;
    Ev.Version = std::move(Ver);
    Ev.Offset = Sec.FileOffset + I;
    Ev.Address = Sec.VirtualAddress + I;
    Ev.HasAddress = Sec.VirtualAddress != 0;
    Ev.RawText = std::move(*Text);
    OutEvidence.push_back(std::move(Ev));
    I += ByteLen;
  }

  // ASCII branch strings.
  for (size_t I = 0; I + 16 <= N; ++I) {
    if (B[I] != '+' || B[I + 1] != '+')
      continue;
    if (I > 0 && B[I - 1] == '+')
      continue;
    if (overlapsAny(CapturedSpans, Sec.FileOffset + I))
      continue;
    size_t ByteLen = 0;
    auto Text = readASCIIString(B, I, &ByteLen);
    if (!Text)
      continue;
    uint16_t ExpMaj = 0;
    size_t PrefLen = 0;
    if (!matchReleaseBranchPrefix(*Text, ExpMaj, PrefLen))
      continue;
    UnrealEngineVersion Ver;
    if (!parseBranchString(*Text, Ver))
      continue;
    UnrealEvidence Ev;
    Ev.Kind = UnrealEvidenceKind::BranchStringASCII;
    Ev.Version = std::move(Ver);
    Ev.Offset = Sec.FileOffset + I;
    Ev.Address = Sec.VirtualAddress + I;
    Ev.HasAddress = Sec.VirtualAddress != 0;
    Ev.RawText = std::move(*Text);
    OutEvidence.push_back(std::move(Ev));
    I += ByteLen;
  }
}

bool buildTripletEvidence(StringRef BranchStr, StringRef DateStr,
                          StringRef VersionStr, UnrealEvidenceKind Kind,
                          uint64_t Offset, uint64_t Address, bool HasAddress,
                          UnrealEvidence &OutEv,
                          std::vector<std::string> &InternalConflicts) {
  if (!isValidBuildDate(DateStr))
    return false;
  UnrealEngineVersion BranchVer;
  if (!parseBranchString(BranchStr, BranchVer))
    return false;

  UnrealEngineVersion Ver;
  std::string Conflict;
  if (parseFullVersionString(VersionStr, Ver, &Conflict)) {
    if (!Conflict.empty())
      InternalConflicts.push_back(std::move(Conflict));
    if (Ver.Branch.empty())
      Ver.Branch = BranchVer.Branch;
    else if (canonicalizeBranch(Ver.Branch) !=
             canonicalizeBranch(BranchVer.Branch)) {
      InternalConflicts.push_back(
          "EngineVersionStrings triplet branch " + BranchVer.Branch +
          " disagrees with build_version branch " + Ver.Branch);
    }
    if (Ver.Major != BranchVer.Major || Ver.Minor != BranchVer.Minor) {
      InternalConflicts.push_back(
          "EngineVersionStrings triplet branch " + BranchVer.Branch +
          " disagrees with build_version " + Ver.formatVersion());
    }
  } else if (parseBranchString(VersionStr, Ver)) {
    if (Ver.Major != BranchVer.Major || Ver.Minor != BranchVer.Minor) {
      InternalConflicts.push_back(
          "EngineVersionStrings triplet branch " + BranchVer.Branch +
          " disagrees with build_version " + Ver.Branch);
    }
  } else {
    return false;
  }

  OutEv = {};
  OutEv.Kind = Kind;
  OutEv.Version = std::move(Ver);
  OutEv.Offset = Offset;
  OutEv.Address = Address;
  OutEv.HasAddress = HasAddress;
  OutEv.BuildDate = DateStr.str();
  OutEv.RawText = (BranchStr + " | " + DateStr + " | " + VersionStr).str();
  return true;
}

size_t skipX64Padding(ArrayRef<uint8_t> B, size_t Pos) {
  const size_t Limit = std::min(B.size(), Pos + 16);
  size_t Cur = Pos;
  while (Cur < Limit) {
    if (B[Cur] == 0xCC || B[Cur] == 0x90) {
      ++Cur;
    } else if (Cur + 1 < Limit && B[Cur] == 0x66 && B[Cur + 1] == 0x90) {
      Cur += 2;
    } else {
      // Multi-byte NOP with optional 0x66 / 0x2E prefixes before 0F 1F ModRM.
      size_t P = Cur;
      while (P < Limit && (B[P] == 0x66 || B[P] == 0x2E))
        ++P;
      if (P + 2 < Limit && B[P] == 0x0F && B[P + 1] == 0x1F) {
        uint8_t Mod = (B[P + 2] >> 6) & 3;
        uint8_t RM = B[P + 2] & 7;
        size_t Len = (P - Cur) + 3;
        if (Mod != 3 && RM == 4)
          ++Len;
        if (Mod == 1)
          Len += 1;
        else if (Mod == 2)
          Len += 4;
        if (Cur + Len > Limit)
          break;
        Cur += Len;
        continue;
      }
      break;
    }
    continue;
    if (false) {
    } else {
      break;
    }
  }
  return Cur;
}

/// Match 48 8D 05 <disp32> C3 (lea rax, [rip+disp32]; ret).
bool matchX64LeaRet(ArrayRef<uint8_t> B, size_t Pos, uint64_t SecVA,
                    uint64_t &TargetVA) {
  if (Pos + 8 > B.size())
    return false;
  if (B[Pos] != 0x48 || B[Pos + 1] != 0x8D || B[Pos + 2] != 0x05 ||
      B[Pos + 7] != 0xC3)
    return false;
  const int32_t Disp =
      static_cast<int32_t>(support::endian::read32le(B.data() + Pos + 3));
  TargetVA = static_cast<uint64_t>(static_cast<int64_t>(SecVA + Pos + 7) +
                                   static_cast<int64_t>(Disp));
  return true;
}

void scanEngineVersionStringsX64(ArrayRef<UnrealSectionView> Sections,
                                 const UnrealSectionView &Sec,
                                 std::vector<UnrealEvidence> &OutEvidence,
                                 std::vector<std::string> &InternalConflicts) {
  if (!Sec.Executable || Sec.Bytes.size() < 24)
    return;
  const ArrayRef<uint8_t> B = Sec.Bytes;
  for (size_t I = 0; I + 24 <= B.size(); ++I) {
    uint64_t VA0 = 0;
    if (!matchX64LeaRet(B, I, Sec.VirtualAddress, VA0))
      continue;
    size_t P1 = skipX64Padding(B, I + 8);
    uint64_t VA1 = 0;
    if (!matchX64LeaRet(B, P1, Sec.VirtualAddress, VA1))
      continue;
    size_t P2 = skipX64Padding(B, P1 + 8);
    uint64_t VA2 = 0;
    if (!matchX64LeaRet(B, P2, Sec.VirtualAddress, VA2))
      continue;

    auto S0 = readStringAtVA(Sections, VA0);
    auto S1 = readStringAtVA(Sections, VA1);
    auto S2 = readStringAtVA(Sections, VA2);
    if (!S0 || !S1 || !S2)
      continue;
    UnrealEvidence Ev;
    if (buildTripletEvidence(*S0, *S1, *S2,
                             UnrealEvidenceKind::EngineVersionStringsTripletX64,
                             Sec.FileOffset + I, Sec.VirtualAddress + I,
                             Sec.VirtualAddress != 0, Ev, InternalConflicts)) {
      OutEvidence.push_back(std::move(Ev));
      I = P2 + 7;
    }
  }
}

/// Match adrp x0, #page; add x0, x0, #off12; ret.
bool matchARM64AdrpAddRet(ArrayRef<uint8_t> B, size_t Pos, uint64_t SecVA,
                          uint64_t &TargetVA) {
  if (Pos + 12 > B.size())
    return false;
  const uint32_t I0 = support::endian::read32le(B.data() + Pos);
  const uint32_t I1 = support::endian::read32le(B.data() + Pos + 4);
  const uint32_t I2 = support::endian::read32le(B.data() + Pos + 8);
  // adrp x0, ... : op=1 (bit31), bits[28:24]=10000, Rd=0
  if ((I0 & 0x9F00001Fu) != 0x90000000u)
    return false;
  // add x0, x0, #imm12 (sh=0): bits[31:22]=1001000100, Rn=0, Rd=0
  if ((I1 & 0xFFC003FFu) != 0x91000000u)
    return false;
  // ret (x30): 0xD65F03C0
  if (I2 != 0xD65F03C0u)
    return false;

  const uint32_t ImmLo = (I0 >> 29) & 0x3u;
  const uint32_t ImmHi = (I0 >> 5) & 0x7FFFFu;
  int64_t Imm21 = static_cast<int64_t>((ImmHi << 2) | ImmLo);
  if (Imm21 & (1LL << 20))
    Imm21 |= ~((1LL << 21) - 1);
  const uint64_t PC = SecVA + Pos;
  const uint64_t Page = (PC & ~0xFFFULL) + static_cast<uint64_t>(Imm21 << 12);
  const uint32_t Imm12 = (I1 >> 10) & 0xFFFu;
  TargetVA = Page + Imm12;
  return true;
}

size_t skipARM64Nops(ArrayRef<uint8_t> B, size_t Pos) {
  size_t Cur = Pos;
  for (int K = 0; K < 4 && Cur + 4 <= B.size(); ++K) {
    if (support::endian::read32le(B.data() + Cur) == 0xD503201Fu)
      Cur += 4;
    else
      break;
  }
  return Cur;
}

void scanEngineVersionStringsARM64(ArrayRef<UnrealSectionView> Sections,
                                   const UnrealSectionView &Sec,
                                   std::vector<UnrealEvidence> &OutEvidence,
                                   std::vector<std::string> &InternalConflicts) {
  if (!Sec.Executable || Sec.Bytes.size() < 36)
    return;
  const ArrayRef<uint8_t> B = Sec.Bytes;
  for (size_t I = 0; I + 36 <= B.size(); I += 4) {
    uint64_t VA0 = 0;
    if (!matchARM64AdrpAddRet(B, I, Sec.VirtualAddress, VA0))
      continue;
    size_t P1 = skipARM64Nops(B, I + 12);
    uint64_t VA1 = 0;
    if (!matchARM64AdrpAddRet(B, P1, Sec.VirtualAddress, VA1))
      continue;
    size_t P2 = skipARM64Nops(B, P1 + 12);
    uint64_t VA2 = 0;
    if (!matchARM64AdrpAddRet(B, P2, Sec.VirtualAddress, VA2))
      continue;

    auto S0 = readStringAtVA(Sections, VA0);
    auto S1 = readStringAtVA(Sections, VA1);
    auto S2 = readStringAtVA(Sections, VA2);
    if (!S0 || !S1 || !S2)
      continue;
    UnrealEvidence Ev;
    if (buildTripletEvidence(
            *S0, *S1, *S2,
            UnrealEvidenceKind::EngineVersionStringsTripletARM64,
            Sec.FileOffset + I, Sec.VirtualAddress + I, Sec.VirtualAddress != 0,
            Ev, InternalConflicts)) {
      OutEvidence.push_back(std::move(Ev));
      I = P2 + 8;
    }
  }
}

struct X64MemOp {
  uint8_t BaseReg = 0; // 0..15, or 0xFF for RIP-relative
  uint8_t IndexReg = 0xFF;
  uint8_t Scale = 0;
  int64_t Disp = 0;
  size_t EndPos = 0;

  bool sameBase(const X64MemOp &Other) const {
    return BaseReg == Other.BaseReg && IndexReg == Other.IndexReg &&
           Scale == Other.Scale;
  }
};

bool decodeX64ModRM(ArrayRef<uint8_t> B, size_t ModRMPos, uint8_t Rex,
                    X64MemOp &Out, uint8_t &RegField) {
  if (ModRMPos >= B.size())
    return false;
  const uint8_t ModRM = B[ModRMPos];
  const uint8_t Mod = (ModRM >> 6) & 3;
  RegField = (ModRM >> 3) & 7;
  const uint8_t RM = ModRM & 7;
  if (Mod == 3)
    return false; // register operand, not memory

  const uint8_t RexB = (Rex & 0x01) ? 8 : 0;
  const uint8_t RexX = (Rex & 0x02) ? 8 : 0;
  size_t Pos = ModRMPos + 1;

  Out = {};
  if (Mod == 0 && RM == 5) {
    if (Pos + 4 > B.size())
      return false;
    Out.BaseReg = 0xFF; // RIP-relative
    Out.Disp = static_cast<int32_t>(support::endian::read32le(B.data() + Pos));
    Pos += 4;
    Out.EndPos = Pos;
    return true;
  }

  if (RM == 4) {
    if (Pos >= B.size())
      return false;
    const uint8_t SIB = B[Pos++];
    Out.Scale = (SIB >> 6) & 3;
    const uint8_t Idx = ((SIB >> 3) & 7) | RexX;
    const uint8_t Base = (SIB & 7) | RexB;
    Out.IndexReg = (Idx == 4) ? 0xFF : Idx;
    if (Mod == 0 && (SIB & 7) == 5) {
      if (Pos + 4 > B.size())
        return false;
      Out.BaseReg = 0xFE; // disp32 only
      Out.Disp =
          static_cast<int32_t>(support::endian::read32le(B.data() + Pos));
      Pos += 4;
      Out.EndPos = Pos;
      return true;
    }
    Out.BaseReg = Base;
  } else {
    Out.BaseReg = RM | RexB;
  }

  if (Mod == 1) {
    if (Pos + 1 > B.size())
      return false;
    Out.Disp = static_cast<int8_t>(B[Pos]);
    Pos += 1;
  } else if (Mod == 2) {
    if (Pos + 4 > B.size())
      return false;
    Out.Disp = static_cast<int32_t>(support::endian::read32le(B.data() + Pos));
    Pos += 4;
  }
  Out.EndPos = Pos;
  return true;
}

/// Decode mov dword ptr [mem], imm32 or mov dword ptr [mem], reg32.
bool decodeX64Store32(ArrayRef<uint8_t> B, size_t Pos, X64MemOp &Mem,
                      std::optional<uint32_t> &Imm, size_t &InsnLen) {
  size_t Cur = Pos;
  uint8_t Rex = 0;
  if (Cur < B.size() && (B[Cur] & 0xF0) == 0x40) {
    Rex = B[Cur++];
    if (Rex & 0x08) // REX.W means 64-bit, not 32-bit
      return false;
  }
  if (Cur >= B.size())
    return false;
  const uint8_t Op = B[Cur++];
  uint8_t RegField = 0;
  if (Op == 0xC7) {
    if (!decodeX64ModRM(B, Cur, Rex, Mem, RegField) || RegField != 0)
      return false;
    if (Mem.EndPos + 4 > B.size())
      return false;
    Imm = support::endian::read32le(B.data() + Mem.EndPos);
    InsnLen = (Mem.EndPos + 4) - Pos;
    return true;
  }
  if (Op == 0x89) {
    if (!decodeX64ModRM(B, Cur, Rex, Mem, RegField))
      return false;
    Imm = std::nullopt;
    InsnLen = Mem.EndPos - Pos;
    return true;
  }
  return false;
}

/// Decode mov word ptr [mem], imm16 or mov word ptr [mem], reg16.
bool decodeX64Store16(ArrayRef<uint8_t> B, size_t Pos, X64MemOp &Mem,
                      std::optional<uint16_t> &Imm, size_t &InsnLen) {
  if (Pos >= B.size() || B[Pos] != 0x66)
    return false;
  size_t Cur = Pos + 1;
  uint8_t Rex = 0;
  if (Cur < B.size() && (B[Cur] & 0xF0) == 0x40) {
    Rex = B[Cur++];
    if (Rex & 0x08)
      return false;
  }
  if (Cur >= B.size())
    return false;
  const uint8_t Op = B[Cur++];
  uint8_t RegField = 0;
  if (Op == 0xC7) {
    if (!decodeX64ModRM(B, Cur, Rex, Mem, RegField) || RegField != 0)
      return false;
    if (Mem.EndPos + 2 > B.size())
      return false;
    Imm = support::endian::read16le(B.data() + Mem.EndPos);
    InsnLen = (Mem.EndPos + 2) - Pos;
    return true;
  }
  if (Op == 0x89) {
    if (!decodeX64ModRM(B, Cur, Rex, Mem, RegField))
      return false;
    Imm = std::nullopt;
    InsnLen = Mem.EndPos - Pos;
    return true;
  }
  return false;
}

/// Scan executable sections for FEngineVersionBase immediate stores:
///   mov dword ptr [X + disp], (major | (minor << 16))
///   mov word  ptr [X + disp + 4], patch (imm16 <= 30 or reg16)
///   ... (within 32 bytes) ...
///   mov dword ptr [X + disp + 8], changelist (imm32 or reg32)
void scanFEngineVersionStoresX64(const UnrealSectionView &Sec,
                                 std::vector<UnrealEvidence> &OutEvidence) {
  if (!Sec.Executable || Sec.Bytes.size() < 16)
    return;
  const ArrayRef<uint8_t> B = Sec.Bytes;
  for (size_t I = 0; I + 16 <= B.size(); ++I) {
    // Fast pre-filter: must start with C7 or 41..47 C7.
    if (B[I] != 0xC7 && !((B[I] & 0xF8) == 0x40 && I + 1 < B.size() && B[I + 1] == 0xC7))
      continue;
    X64MemOp MajMinMem;
    std::optional<uint32_t> MajMinImm;
    size_t Len0 = 0;
    if (!decodeX64Store32(B, I, MajMinMem, MajMinImm, Len0) || !MajMinImm)
      continue;
    if (MajMinMem.BaseReg != 0xFF && (MajMinMem.Disp % 4) != 0)
      continue;

    const uint16_t Major = static_cast<uint16_t>(*MajMinImm & 0xFFFFu);
    const uint16_t Minor = static_cast<uint16_t>(*MajMinImm >> 16);
    if (!isPlausibleStoreVersion(Major, Minor))
      continue;

    // Immediately following instruction must store Patch at +4.
    const size_t P1 = I + Len0;
    X64MemOp PatchMem;
    std::optional<uint16_t> PatchImm;
    size_t Len1 = 0;
    if (!decodeX64Store16(B, P1, PatchMem, PatchImm, Len1))
      continue;
    if (!PatchMem.sameBase(MajMinMem))
      continue;
    const int64_t ExpectedPatchDisp =
        MajMinMem.BaseReg == 0xFF
            ? (MajMinMem.Disp - static_cast<int64_t>(Len1) + 4)
            : (MajMinMem.Disp + 4);
    if (PatchMem.Disp != ExpectedPatchDisp)
      continue;
    if (PatchImm && *PatchImm > kMaxPatchVersion)
      continue;

    // Within the next 32 bytes, look for the Changelist store at +8.
    bool FoundCLStore = false;
    std::optional<uint32_t> CLImm;
    const size_t SearchStart = P1 + Len1;
    const size_t SearchEnd = std::min(B.size(), SearchStart + 32);
    for (size_t J = SearchStart; J + 3 <= SearchEnd; ++J) {
      X64MemOp CLMem;
      std::optional<uint32_t> CandImm;
      size_t Len2 = 0;
      if (!decodeX64Store32(B, J, CLMem, CandImm, Len2))
        continue;
      if (!CLMem.sameBase(MajMinMem))
        continue;
      const int64_t ExpectedCLDisp =
          MajMinMem.BaseReg == 0xFF
              ? (MajMinMem.Disp - static_cast<int64_t>((J + Len2) - (I + Len0)) + 8)
              : (MajMinMem.Disp + 8);
      if (CLMem.Disp != ExpectedCLDisp)
        continue;
      if (CandImm) {
        const uint32_t CleanCL = *CandImm & 0x7FFFFFFFu;
        if (CleanCL != 0 && !isPlausibleChangelist(CleanCL))
          break;
        if (CleanCL != 0)
          CLImm = CleanCL;
      }
      FoundCLStore = true;
      break;
    }
    if (!FoundCLStore || !PatchImm)
      continue;
    if (Minor == 0 && !CLImm)
      continue;
    if (Major >= 6 && !CLImm)
      continue;

    UnrealEvidence Ev;
    Ev.Kind = UnrealEvidenceKind::FEngineVersionStoreX64;
    Ev.Version.Major = Major;
    Ev.Version.Minor = Minor;
    Ev.Version.Patch = PatchImm;
    Ev.Version.Changelist = CLImm;
    Ev.Offset = Sec.FileOffset + I;
    Ev.Address = Sec.VirtualAddress + I;
    Ev.HasAddress = Sec.VirtualAddress != 0;
    Ev.RawText = Ev.Version.formatVersion();
    OutEvidence.push_back(std::move(Ev));
    I = P1 + Len1 - 1;
  }
}


/// Match 32-bit x86 mov eax, imm32; ret (B8 <imm32> C3).
bool matchX86MovEaxRet(ArrayRef<uint8_t> B, size_t Pos, uint64_t &TargetVA) {
  if (Pos + 6 > B.size())
    return false;
  if (B[Pos] != 0xB8 || B[Pos + 5] != 0xC3)
    return false;
  TargetVA = support::endian::read32le(B.data() + Pos + 1);
  return TargetVA != 0;
}

void scanEngineVersionStringsX86(ArrayRef<UnrealSectionView> Sections,
                                 const UnrealSectionView &Sec,
                                 std::vector<UnrealEvidence> &OutEvidence,
                                 std::vector<std::string> &InternalConflicts) {
  if (Sec.Is64Bit || !Sec.Executable || Sec.Bytes.size() < 18)
    return;
  const ArrayRef<uint8_t> B = Sec.Bytes;
  for (size_t I = 0; I + 18 <= B.size(); ++I) {
    uint64_t VA0 = 0;
    if (!matchX86MovEaxRet(B, I, VA0))
      continue;
    size_t P1 = skipX64Padding(B, I + 6);
    uint64_t VA1 = 0;
    if (!matchX86MovEaxRet(B, P1, VA1))
      continue;
    size_t P2 = skipX64Padding(B, P1 + 6);
    uint64_t VA2 = 0;
    if (!matchX86MovEaxRet(B, P2, VA2))
      continue;
    auto S0 = readStringAtVA(Sections, VA0);
    auto S1 = readStringAtVA(Sections, VA1);
    auto S2 = readStringAtVA(Sections, VA2);
    if (!S0 || !S1 || !S2)
      continue;
    UnrealEvidence Ev;
    if (buildTripletEvidence(*S0, *S1, *S2,
                             UnrealEvidenceKind::EngineVersionStringsTripletX86,
                             Sec.FileOffset + I, Sec.VirtualAddress + I,
                             Sec.VirtualAddress != 0, Ev, InternalConflicts)) {
      OutEvidence.push_back(std::move(Ev));
      I = P2 + 5;
    }
  }
}

/// Scan 32-bit x86 executable sections for FEngineVersionBase immediate stores.
void scanFEngineVersionStoresX86(const UnrealSectionView &Sec,
                                 std::vector<UnrealEvidence> &OutEvidence) {
  if (Sec.Is64Bit || !Sec.Executable || Sec.Bytes.size() < 16)
    return;
  const ArrayRef<uint8_t> B = Sec.Bytes;
  for (size_t I = 0; I + 16 <= B.size(); ++I) {
    if (B[I] != 0xC7)
      continue;
    X64MemOp MajMinMem;
    std::optional<uint32_t> MajMinImm;
    size_t Len0 = 0;
    if (!decodeX64Store32(B, I, MajMinMem, MajMinImm, Len0) || !MajMinImm)
      continue;
    if ((MajMinMem.Disp % 4) != 0)
      continue;

    const uint16_t Major = static_cast<uint16_t>(*MajMinImm & 0xFFFFu);
    const uint16_t Minor = static_cast<uint16_t>(*MajMinImm >> 16);
    if (!isPlausibleStoreVersion(Major, Minor))
      continue;

    const size_t P1 = I + Len0;
    X64MemOp PatchMem;
    std::optional<uint16_t> PatchImm;
    size_t Len1 = 0;
    if (!decodeX64Store16(B, P1, PatchMem, PatchImm, Len1))
      continue;
    // In 32-bit x86, Mod==0 && RM==5 is absolute disp32, not RIP-relative.
    if (!PatchMem.sameBase(MajMinMem) || PatchMem.Disp != MajMinMem.Disp + 4)
      continue;
    if (PatchImm && *PatchImm > kMaxPatchVersion)
      continue;

    bool FoundCLStore = false;
    std::optional<uint32_t> CLImm;
    const size_t SearchStart = P1 + Len1;
    const size_t SearchEnd = std::min(B.size(), SearchStart + 32);
    for (size_t J = SearchStart; J + 3 <= SearchEnd; ++J) {
      if (B[J] != 0xC7 && B[J] != 0x89)
        continue;
      X64MemOp CLMem;
      std::optional<uint32_t> CandImm;
      size_t Len2 = 0;
      if (!decodeX64Store32(B, J, CLMem, CandImm, Len2))
        continue;
      if (!CLMem.sameBase(MajMinMem) || CLMem.Disp != MajMinMem.Disp + 8)
        continue;
      if (CandImm) {
        const uint32_t CleanCL = *CandImm & 0x7FFFFFFFu;
        if (CleanCL != 0 && !isPlausibleChangelist(CleanCL))
          break;
        if (CleanCL != 0)
          CLImm = CleanCL;
      }
      FoundCLStore = true;
      break;
    }
    if (!FoundCLStore || !PatchImm)
      continue;
    if (Minor == 0 && !CLImm)
      continue;
    if (Major >= 6 && !CLImm)
      continue;

    UnrealEvidence Ev;
    Ev.Kind = UnrealEvidenceKind::FEngineVersionStoreX86;
    Ev.Version.Major = Major;
    Ev.Version.Minor = Minor;
    Ev.Version.Patch = PatchImm;
    Ev.Version.Changelist = CLImm;
    Ev.Offset = Sec.FileOffset + I;
    Ev.Address = Sec.VirtualAddress + I;
    Ev.HasAddress = Sec.VirtualAddress != 0;
    Ev.RawText = Ev.Version.formatVersion();
    OutEvidence.push_back(std::move(Ev));
    I = P1 + Len1 - 1;
  }
}

/// Scan AArch64 executable sections for FEngineVersionBase immediate stores:
///   movz wR, #major ; [movk wR, #minor, lsl #16] ; str wR, [Xn, #off]
///   strh wP, [Xn, #(off+4)]  (wP from movz #patch or wzr)
///   str  wC, [Xn, #(off+8)]  (wC from movz + movk #changelist)
void scanFEngineVersionStoresARM64(const UnrealSectionView &Sec,
                                   std::vector<UnrealEvidence> &OutEvidence) {
  if (!Sec.Is64Bit || !Sec.Executable || Sec.Bytes.size() < 20)
    return;
  const ArrayRef<uint8_t> B = Sec.Bytes;
  const size_t NumInsns = B.size() / 4;
  auto ReadInsn = [&](size_t Idx) -> uint32_t {
    return support::endian::read32le(B.data() + Idx * 4);
  };
  auto EvalRegConst = [&](size_t EndIdx, uint8_t Reg,
                          size_t Lookback) -> std::optional<uint32_t> {
    if (Reg == 31)
      return 0u;
    uint32_t Val = 0;
    bool HaveLow = false;
    const size_t Start = EndIdx > Lookback ? EndIdx - Lookback : 0;
    for (size_t K = Start; K < EndIdx; ++K) {
      const uint32_t Insn = ReadInsn(K);
      const uint8_t Rd = Insn & 0x1Fu;
      if (Rd != Reg)
        continue;
      if ((Insn & 0xFFE00000u) == 0x52800000u) {
        // movz wRd, #imm16, lsl #0
        Val = (Insn >> 5) & 0xFFFFu;
        HaveLow = true;
      } else if ((Insn & 0xFFE00000u) == 0x52A00000u) {
        // movz wRd, #imm16, lsl #16
        Val = ((Insn >> 5) & 0xFFFFu) << 16;
        HaveLow = true;
      } else if ((Insn & 0xFFE00000u) == 0x72A00000u && HaveLow) {
        // movk wRd, #imm16, lsl #16
        Val = (Val & 0xFFFFu) | (((Insn >> 5) & 0xFFFFu) << 16);
      } else if ((Insn & 0xFFE00000u) == 0x72800000u && HaveLow) {
        // movk wRd, #imm16, lsl #0
        Val = (Val & 0xFFFF0000u) | ((Insn >> 5) & 0xFFFFu);
      } else {
        HaveLow = false;
      }
    }
    return HaveLow ? std::optional<uint32_t>(Val) : std::nullopt;
  };

  for (size_t I = 1; I + 2 < NumInsns; ++I) {
    const uint32_t StrMajMin = ReadInsn(I);
    // str wRt, [Xn, #imm12*4]
    if ((StrMajMin & 0xFFC00000u) != 0xB9000000u)
      continue;
    const uint8_t Rt = StrMajMin & 0x1Fu;
    const uint8_t Rn = (StrMajMin >> 5) & 0x1Fu;
    const uint32_t BaseOff = ((StrMajMin >> 10) & 0xFFFu) * 4u;
    auto MajMin = EvalRegConst(I, Rt, 6);
    if (!MajMin)
      continue;
    const uint16_t Major = static_cast<uint16_t>(*MajMin & 0xFFFFu);
    const uint16_t Minor = static_cast<uint16_t>(*MajMin >> 16);
    if (!isPlausibleStoreVersion(Major, Minor))
      continue;

    bool FoundPatch = false;
    std::optional<uint16_t> PatchImm;
    size_t PatchIdx = I;
    const size_t PatchLimit = std::min(NumInsns, I + 10);
    for (size_t J = I + 1; J < PatchLimit; ++J) {
      const uint32_t Insn = ReadInsn(J);
      // strh wRp, [Xn, #imm12*2]
      if ((Insn & 0xFFC00000u) != 0x79000000u)
        continue;
      if (((Insn >> 5) & 0x1Fu) != Rn)
        continue;
      const uint32_t Off = ((Insn >> 10) & 0xFFFu) * 2u;
      if (Off != BaseOff + 4u)
        continue;
      FoundPatch = true;
      PatchIdx = J;
      const uint8_t Rp = Insn & 0x1Fu;
      if (auto PVal = EvalRegConst(J, Rp, 8)) {
        if (*PVal > kMaxPatchVersion) {
          FoundPatch = false;
          break;
        }
        PatchImm = static_cast<uint16_t>(*PVal);
      }
      break;
    }
    if (!FoundPatch)
      continue;

    bool FoundCL = false;
    std::optional<uint32_t> CLImm;
    const size_t CLLimit = std::min(NumInsns, PatchIdx + 16);
    for (size_t K = PatchIdx + 1; K < CLLimit; ++K) {
      const uint32_t Insn = ReadInsn(K);
      if ((Insn & 0xFFC00000u) != 0xB9000000u)
        continue;
      if (((Insn >> 5) & 0x1Fu) != Rn)
        continue;
      const uint32_t Off = ((Insn >> 10) & 0xFFFu) * 4u;
      if (Off != BaseOff + 8u)
        continue;
      const uint8_t Rc = Insn & 0x1Fu;
      if (auto CVal = EvalRegConst(K, Rc, 10)) {
        const uint32_t CleanCL = *CVal & 0x7FFFFFFFu;
        if (CleanCL != 0 && !isPlausibleChangelist(CleanCL))
          break;
        if (CleanCL != 0)
          CLImm = CleanCL;
      }
      FoundCL = true;
      break;
    }
    if (!FoundCL || !PatchImm)
      continue;
    if (Minor == 0 && !CLImm)
      continue;
    if (Major >= 6 && !CLImm)
      continue;

    UnrealEvidence Ev;
    Ev.Kind = UnrealEvidenceKind::FEngineVersionStoreARM64;
    Ev.Version.Major = Major;
    Ev.Version.Minor = Minor;
    Ev.Version.Patch = PatchImm;
    Ev.Version.Changelist = CLImm;
    Ev.Offset = Sec.FileOffset + I * 4;
    Ev.Address = Sec.VirtualAddress + I * 4;
    Ev.HasAddress = Sec.VirtualAddress != 0;
    Ev.RawText = Ev.Version.formatVersion();
    OutEvidence.push_back(std::move(Ev));
    I = PatchIdx;
  }
}

/// Parse UE3/UDK build strings such as:
///   "UDK-2015-02"
///   "UDK-2015-02-CL-2424394"
///   "UDK-2014-02 (12097, CL 1999891)"
///   "Unreal Engine 3 (EngineVersion 12791, Changelist 2424394)"
bool parseUE3BuildString(StringRef Text, UnrealEngineVersion &Out) {
  Out = {};
  bool Matched = false;
  // 1. UDK-YYYY-MM
  const size_t UdkPos = Text.find("UDK-20");
  if (UdkPos != StringRef::npos && UdkPos + 11 <= Text.size()) {
    StringRef Tag = Text.substr(UdkPos, 11);
    if (isDigit(Tag[4]) && isDigit(Tag[5]) && isDigit(Tag[6]) &&
        isDigit(Tag[7]) && Tag[8] == '-' && isDigit(Tag[9]) &&
        isDigit(Tag[10])) {
      Out.Major = 3;
      Out.Minor = 0;
      Out.Branch = Tag.str();
      Matched = true;
    }
  }
  // 2. "Unreal Engine 3" / "UnrealEngine3" paired with EngineVersion/Changelist
  const bool HasUE3Name =
      Text.contains("Unreal Engine 3") || Text.contains("UnrealEngine3");
  // Extract optional Changelist: "-CL-<num>" or "Changelist[:= ]+<num>"
  auto ExtractAfter = [&](StringRef Keyword, uint32_t MinV,
                          uint32_t MaxV) -> std::optional<uint32_t> {
    size_t Pos = Text.find(Keyword);
    if (Pos == StringRef::npos)
      return std::nullopt;
    StringRef Tail = Text.drop_front(Pos + Keyword.size());
    while (!Tail.empty() &&
           (Tail.front() == ' ' || Tail.front() == ':' || Tail.front() == '=' ||
            Tail.front() == '-'))
      Tail = Tail.drop_front();
    size_t End = 0;
    while (End < Tail.size() && isDigit(Tail[End]))
      ++End;
    uint32_t Val = 0;
    if (End > 0 && parseU32(Tail.take_front(End), Val) && Val >= MinV &&
        Val <= MaxV)
      return Val;
    return std::nullopt;
  };
  if (auto CL = ExtractAfter("-CL-", 100000u, 9999999u))
    Out.Changelist = CL;
  else if (auto CL = ExtractAfter("Changelist", 100000u, 9999999u))
    Out.Changelist = CL;
  else if (auto CL = ExtractAfter("CL ", 100000u, 9999999u))
    Out.Changelist = CL;
  else if (auto CL = ExtractAfter("BuiltFromChangeList", 100000u, 9999999u))
    Out.Changelist = CL;

  if (auto EV = ExtractAfter("EngineVersion", 1000u, 30000u))
    Out.EngineVersion = EV;
  else if (auto EV = ExtractAfter("Engine Version", 1000u, 30000u))
    Out.EngineVersion = EV;

  if (!Matched && HasUE3Name && (Out.EngineVersion || Out.Changelist)) {
    Out.Major = 3;
    Out.Minor = 0;
    Out.Branch = "UnrealEngine3";
    Matched = true;
  }
  return Matched;
}

void scanUE3BuildStrings(const UnrealSectionView &Sec,
                         std::vector<UnrealEvidence> &OutEvidence) {
  const ArrayRef<uint8_t> B = Sec.Bytes;
  const size_t N = B.size();

  // UTF-16LE scan for "UDK-20" or "Unreal"
  for (size_t I = 0; I + 20 <= N; ++I) {
    if (B[I + 1] != 0)
      continue;
    const bool IsUdk =
        B[I] == 'U' && B[I + 2] == 'D' && B[I + 3] == 0 && B[I + 4] == 'K' &&
        B[I + 5] == 0 && B[I + 6] == '-' && B[I + 7] == 0;
    const bool IsUE3 =
        B[I] == 'U' && B[I + 2] == 'n' && B[I + 3] == 0 && B[I + 4] == 'r' &&
        B[I + 5] == 0 && B[I + 6] == 'e' && B[I + 7] == 0 && B[I + 8] == 'a' &&
        B[I + 9] == 0 && B[I + 10] == 'l' && B[I + 11] == 0;
    if (!IsUdk && !IsUE3)
      continue;
    size_t ByteLen = 0;
    auto Text = readUTF16LEString(B, I, &ByteLen);
    if (!Text)
      continue;
    UnrealEngineVersion Ver;
    if (!parseUE3BuildString(*Text, Ver))
      continue;
    UnrealEvidence Ev;
    Ev.Kind = UnrealEvidenceKind::UE3BuildStringUTF16;
    Ev.Version = std::move(Ver);
    Ev.Offset = Sec.FileOffset + I;
    Ev.Address = Sec.VirtualAddress + I;
    Ev.HasAddress = Sec.VirtualAddress != 0;
    Ev.RawText = std::move(*Text);
    OutEvidence.push_back(std::move(Ev));
    I += ByteLen;
  }

  // ASCII scan for "UDK-20" or "Unreal"
  for (size_t I = 0; I + 11 <= N; ++I) {
    if (B[I] != 'U')
      continue;
    const bool IsUdk =
        I + 11 <= N && std::memcmp(B.data() + I, "UDK-20", 6) == 0;
    const bool IsUE3 =
        I + 13 <= N && (std::memcmp(B.data() + I, "Unreal Engine 3", 15) == 0 ||
                        std::memcmp(B.data() + I, "UnrealEngine3", 13) == 0);
    if (!IsUdk && !IsUE3)
      continue;
    if (I > 0 && isAlphaNum(static_cast<char>(B[I - 1])))
      continue;
    size_t ByteLen = 0;
    auto Text = readASCIIString(B, I, &ByteLen);
    if (!Text)
      continue;
    UnrealEngineVersion Ver;
    if (!parseUE3BuildString(*Text, Ver))
      continue;
    UnrealEvidence Ev;
    Ev.Kind = UnrealEvidenceKind::UE3BuildStringASCII;
    Ev.Version = std::move(Ver);
    Ev.Offset = Sec.FileOffset + I;
    Ev.Address = Sec.VirtualAddress + I;
    Ev.HasAddress = Sec.VirtualAddress != 0;
    Ev.RawText = std::move(*Text);
    OutEvidence.push_back(std::move(Ev));
    I += ByteLen;
  }
}


bool hasUE3BinaryMarker(ArrayRef<UnrealSectionView> Sections) {
  static constexpr uint8_t kU16UE3[] = {'U', 0, 'n', 0, 'r', 0, 'e', 0, 'a', 0,
                                        'l', 0, 'E', 0, 'n', 0, 'g', 0, 'i', 0,
                                        'n', 0, 'e', 0, '3', 0};
  static constexpr uint8_t kU16GEV[] = {'G', 0, 'E', 0, 'n', 0, 'g', 0, 'i', 0,
                                        'n', 0, 'e', 0, 'V', 0, 'e', 0, 'r', 0,
                                        's', 0, 'i', 0, 'o', 0, 'n', 0};
  for (const auto &Sec : Sections) {
    if (Sec.Bytes.size() < sizeof(kU16UE3))
      continue;
    StringRef Raw(reinterpret_cast<const char *>(Sec.Bytes.data()),
                  Sec.Bytes.size());
    if (Raw.contains(StringRef(reinterpret_cast<const char *>(kU16UE3),
                               sizeof(kU16UE3))) ||
        Raw.contains(StringRef(reinterpret_cast<const char *>(kU16GEV),
                               sizeof(kU16GEV))) ||
        Raw.contains("UnrealEngine3") || Raw.contains("GEngineVersion"))
      return true;
  }
  return false;
}

/// Scan PE .rsrc (or non-executable sections) for VS_FIXEDFILEINFO + StringFileInfo.
void scanPEVersionResource(ArrayRef<UnrealSectionView> AllSections,
                           const UnrealSectionView &Sec,
                           std::vector<UnrealEvidence> &OutEvidence) {
  if (Sec.Executable || Sec.Bytes.size() < 52)
    return;
  const ArrayRef<uint8_t> B = Sec.Bytes;
  const size_t N = B.size();
  for (size_t I = 0; I + 52 <= N; I += 4) {
    if (B[I] != 0xBD || B[I + 1] != 0x04 || B[I + 2] != 0xEF ||
        B[I + 3] != 0xFE)
      continue;
    const uint32_t FVMS = support::endian::read32le(B.data() + I + 8);
    const uint32_t FVLS = support::endian::read32le(B.data() + I + 12);
    const uint16_t Major = static_cast<uint16_t>(FVMS >> 16);
    const uint16_t Minor = static_cast<uint16_t>(FVMS & 0xFFFFu);
    const uint16_t Patch = static_cast<uint16_t>(FVLS >> 16);

    // Collect UTF-16LE strings in the 1.5 KB StringFileInfo window after VS_FIXEDFILEINFO.
    const size_t WinEnd = std::min(N, I + 1536);
    std::vector<std::string> RsrcStrings;
    for (size_t P = I + 52; P + 8 <= WinEnd; P += 2) {
      if (B[P] >= 0x20 && B[P] <= 0x7E && B[P + 1] == 0) {
        size_t BLen = 0;
        if (auto S = readUTF16LEString(B.slice(0, WinEnd), P, &BLen)) {
          if (S->size() >= 3)
            RsrcStrings.push_back(std::move(*S));
          P += BLen;
        }
      }
    }

    bool HasUnrealMarker = false;
    std::string Branch;
    std::optional<uint32_t> CL;
    for (size_t K = 0; K < RsrcStrings.size(); ++K) {
      const StringRef S = RsrcStrings[K];
      if (S.contains("Epic Games") || S == "UnrealEngine" ||
          S.contains("Unreal Engine"))
        HasUnrealMarker = true;
      if (S.starts_with("++") || S.contains("+UE4") || S.contains("+UE5") ||
          S.contains("+UE6")) {
        HasUnrealMarker = true;
        if (S.starts_with("++") && Branch.empty()) {
          size_t CLPos = S.find("-CL-");
          if (CLPos != StringRef::npos) {
            Branch = S.take_front(CLPos).str();
            StringRef Tail = S.drop_front(CLPos + 4);
            size_t End = 0;
            while (End < Tail.size() && isDigit(Tail[End]))
              ++End;
            uint32_t Val = 0;
            if (End > 0 && parseU32(Tail.take_front(End), Val) &&
                isPlausibleChangelist(Val))
              CL = Val;
          } else {
            Branch = S.str();
          }
        }
      }
    }

    if (isPlausibleUnrealVersion(Major, Minor) && Patch <= kMaxPatchVersion &&
        HasUnrealMarker) {
      UnrealEvidence Ev;
      Ev.Kind = UnrealEvidenceKind::PEVersionResource;
      Ev.Version.Major = Major;
      Ev.Version.Minor = Minor;
      Ev.Version.Patch = Patch;
      Ev.Version.Changelist = CL;
      Ev.Version.Branch = Branch.empty() ? std::string() : canonicalizeBranch(Branch);
      Ev.Offset = Sec.FileOffset + I;
      Ev.Address = Sec.VirtualAddress + I;
      Ev.HasAddress = Sec.VirtualAddress != 0;
      Ev.RawText = Ev.Version.formatVersion() +
                   (Branch.empty() ? "" : (" (" + Branch + ")"));
      OutEvidence.push_back(std::move(Ev));
      break;
    }

    // UE3 / UDK pattern: FixedFileVer = 1.0.<GEngineVersion>.0 with UE3 markers.
    if (Major == 1 && Minor == 0 && Patch >= 1000 && Patch <= 30000 &&
        hasUE3BinaryMarker(AllSections)) {
      UnrealEvidence Ev;
      Ev.Kind = UnrealEvidenceKind::PEVersionResource;
      Ev.Version.Major = 3;
      Ev.Version.Minor = 0;
      Ev.Version.EngineVersion = Patch;
      Ev.Offset = Sec.FileOffset + I;
      Ev.Address = Sec.VirtualAddress + I;
      Ev.HasAddress = Sec.VirtualAddress != 0;
      Ev.RawText = "1.0." + std::to_string(Patch) + ".0 (UE3 GEngineVersion)";
      OutEvidence.push_back(std::move(Ev));
      break;
    }
  }
}

bool isBinaryEvidenceKind(UnrealEvidenceKind Kind) {
  return Kind != UnrealEvidenceKind::AdjacentBuildManifest;
}

} // namespace

StringRef engineBuildStateName(EngineBuildState State) {
  switch (State) {
  case EngineBuildState::Unknown:
    return "unknown";
  case EngineBuildState::DeclaredOnly:
    return "declared_only";
  case EngineBuildState::Exact:
    return "exact";
  case EngineBuildState::Conflict:
    return "conflict";
  }
  return "unknown";
}

StringRef unrealEvidenceKindName(UnrealEvidenceKind Kind) {
  switch (Kind) {
  case UnrealEvidenceKind::FullVersionStringUTF16:
    return "full_version_utf16";
  case UnrealEvidenceKind::FullVersionStringASCII:
    return "full_version_ascii";
  case UnrealEvidenceKind::EngineVersionStringsTripletX64:
    return "engine_version_strings_x64";
  case UnrealEvidenceKind::EngineVersionStringsTripletX86:
    return "engine_version_strings_x86";
  case UnrealEvidenceKind::EngineVersionStringsTripletARM64:
    return "engine_version_strings_arm64";
  case UnrealEvidenceKind::FEngineVersionStoreX64:
    return "fengine_version_store_x64";
  case UnrealEvidenceKind::FEngineVersionStoreX86:
    return "fengine_version_store_x86";
  case UnrealEvidenceKind::FEngineVersionStoreARM64:
    return "fengine_version_store_arm64";
  case UnrealEvidenceKind::BranchStringUTF16:
    return "branch_string_utf16";
  case UnrealEvidenceKind::BranchStringASCII:
    return "branch_string_ascii";
  case UnrealEvidenceKind::UE3BuildStringUTF16:
    return "ue3_build_string_utf16";
  case UnrealEvidenceKind::UE3BuildStringASCII:
    return "ue3_build_string_ascii";
  case UnrealEvidenceKind::PEVersionResource:
    return "pe_version_resource";
  case UnrealEvidenceKind::AdjacentBuildManifest:
    return "adjacent_build_manifest";
  }
  return "unknown";
}

std::string UnrealEngineVersion::formatVersion() const {
  if (Major == 3) {
    if (EngineVersion)
      return "3 (EngineVersion " + std::to_string(*EngineVersion) + ")";
    if (!Branch.empty() && StringRef(Branch).starts_with("UDK-"))
      return Branch;
    return "3";
  }
  std::string Out = std::to_string(Major) + "." + std::to_string(Minor);
  if (Patch)
    Out += "." + std::to_string(*Patch);
  return Out;
}

ArrayRef<OfficialUnrealRelease> officialUnrealReleases() {
  return ArrayRef<OfficialUnrealRelease>(kOfficialUnrealReleases);
}

ArrayRef<OfficialUDKRelease> officialUDKReleases() {
  return ArrayRef<OfficialUDKRelease>(kOfficialUDKReleases);
}

const OfficialUDKRelease *
lookupOfficialUDKRelease(StringRef Label, std::optional<uint32_t> EngineVersion,
                         std::optional<uint32_t> Changelist) {
  for (const auto &Row : kOfficialUDKReleases) {
    int Matches = 0;
    if (!Label.empty() && Label.starts_with("UDK-")) {
      if (Label != Row.Label)
        continue;
      ++Matches;
    }
    if (EngineVersion) {
      if (*EngineVersion != Row.EngineVersion)
        continue;
      ++Matches;
    }
    if (Changelist) {
      if (*Changelist != Row.Changelist)
        continue;
      ++Matches;
    }
    if (Matches >= 2)
      return &Row;
  }
  return nullptr;
}

const OfficialUnrealRelease *
lookupOfficialUnrealRelease(uint16_t Major, uint16_t Minor, uint16_t Patch,
                            uint32_t Changelist, StringRef Branch) {
  const std::string CanonBranch =
      Branch.empty() ? std::string() : canonicalizeBranch(Branch);
  for (const auto &Row : kOfficialUnrealReleases) {
    if (Row.Major == Major && Row.Minor == Minor && Row.Patch == Patch &&
        Row.Changelist == Changelist) {
      if (!CanonBranch.empty() && CanonBranch != Row.Branch)
        return nullptr;
      return &Row;
    }
  }
  return nullptr;
}

bool parseUnrealBuildManifest(StringRef Content, UnrealEvidence &OutEvidence,
                              std::optional<std::string> &OutBuildId,
                              std::string &OutError) {
  OutError.clear();
  OutBuildId.reset();
  if (Content.size() > limits::kMaxUnrealManifestBytes) {
    OutError = "Unreal build manifest exceeds the size limit";
    return false;
  }
  Content.consume_front("ï»¿");
  auto Parsed = json::parse(Content);
  if (!Parsed) {
    OutError = toString(Parsed.takeError());
    return false;
  }
  const auto *Root = Parsed->getAsObject();
  if (!Root) {
    OutError = "Expected a JSON object in Build.version";
    return false;
  }
  auto Branch = Root->getString("BranchName");
  if (!Branch || Branch->empty()) {
    OutError = "Expected an Unreal Build.version manifest with BranchName";
    return false;
  }
  uint16_t Major = 0, Minor = 0, Patch = 0;
  uint32_t CL = 0;
  auto ReadInt = [&](StringRef Key, uint64_t MaxVal, uint64_t &Out) -> bool {
    auto N = Root->getInteger(Key);
    if (!N || *N < 0 || static_cast<uint64_t>(*N) > MaxVal)
      return false;
    Out = static_cast<uint64_t>(*N);
    return true;
  };
  uint64_t Maj64 = 0, Min64 = 0, Patch64 = 0, CL64 = 0;
  if (!ReadInt("MajorVersion", std::numeric_limits<uint16_t>::max(), Maj64) ||
      !ReadInt("MinorVersion", std::numeric_limits<uint16_t>::max(), Min64) ||
      !ReadInt("PatchVersion", kMaxPatchVersion, Patch64) ||
      !ReadInt("Changelist", std::numeric_limits<uint32_t>::max(), CL64)) {
    OutError = "Invalid Unreal build version field in Build.version";
    return false;
  }
  Major = static_cast<uint16_t>(Maj64);
  Minor = static_cast<uint16_t>(Min64);
  Patch = static_cast<uint16_t>(Patch64);
  CL = static_cast<uint32_t>(CL64);
  if (!isPlausibleUnrealVersion(Major, Minor)) {
    OutError = "Unsupported Unreal Engine major.minor version in Build.version";
    return false;
  }

  // Optional module BuildId: strictly separate from engine release version.
  if (auto BuildId = Root->getString("BuildId"); BuildId && !BuildId->empty())
    OutBuildId = BuildId->str();

  OutEvidence = {};
  OutEvidence.Kind = UnrealEvidenceKind::AdjacentBuildManifest;
  OutEvidence.Version.Major = Major;
  OutEvidence.Version.Minor = Minor;
  OutEvidence.Version.Patch = Patch;
  if (CL > 0)
    OutEvidence.Version.Changelist = CL;
  OutEvidence.Version.Branch = Branch->str();
  OutEvidence.RawText = OutEvidence.Version.formatVersion();
  return true;
}

UnrealBuildIdentity detectUnrealBuildIdentity(
    ArrayRef<UnrealSectionView> Sections, ArrayRef<uint8_t> FileBytes,
    ArrayRef<UnrealEvidence> ExtraEvidence,
    const std::filesystem::path *BinaryPath) {
  UnrealBuildIdentity Result;
  std::vector<UnrealEvidence> Collected(ExtraEvidence.begin(),
                                        ExtraEvidence.end());
  SmallVector<UnrealSectionView, 8> ScanSections(Sections.begin(),
                                                 Sections.end());
  if (ScanSections.empty() && !FileBytes.empty())
    ScanSections.push_back({0, 0, FileBytes, false});

  SmallVector<ByteSpan, 16> CapturedFullSpans;
  for (const auto &Sec : ScanSections) {
    if (Sec.Bytes.empty())
      continue;
    scanFullVersionStrings(Sec, Collected, Result.Conflicts, CapturedFullSpans);
  }
  for (const auto &Sec : ScanSections) {
    if (Sec.Bytes.empty())
      continue;
    if (Sec.Is64Bit) {
      scanEngineVersionStringsX64(ScanSections, Sec, Collected,
                                  Result.Conflicts);
      scanEngineVersionStringsARM64(ScanSections, Sec, Collected,
                                    Result.Conflicts);
      scanFEngineVersionStoresX64(Sec, Collected);
      scanFEngineVersionStoresARM64(Sec, Collected);
    } else {
      scanEngineVersionStringsX86(ScanSections, Sec, Collected,
                                  Result.Conflicts);
      scanFEngineVersionStoresX86(Sec, Collected);
    }
    scanBranchStrings(Sec, CapturedFullSpans, Collected);
    scanUE3BuildStrings(Sec, Collected);
    scanPEVersionResource(ScanSections, Sec, Collected);
  }

  // Cross-check adjacent Build.version next to the binary when present.
  if (BinaryPath && !BinaryPath->empty()) {
    std::error_code EC;
    const auto ManifestPath = BinaryPath->parent_path() / "Build.version";
    if (std::filesystem::is_regular_file(ManifestPath, EC) && !EC) {
      auto Buf = MemoryBuffer::getFile(ManifestPath.string());
      if (Buf) {
        UnrealEvidence ManifestEv;
        std::optional<std::string> BuildId;
        std::string ManifestErr;
        if (parseUnrealBuildManifest((*Buf)->getBuffer(), ManifestEv, BuildId,
                                     ManifestErr)) {
          ManifestEv.SourcePath = ManifestPath.string();
          if (BuildId)
            Result.DeclaredBuildId = std::move(BuildId);
          Collected.push_back(std::move(ManifestEv));
        } else {
          Result.ManifestError = std::move(ManifestErr);
        }
      } else {
        Result.ManifestError =
            "Failed to read adjacent Build.version: " + Buf.getError().message();
      }
    }
  }

  Result.Evidence = std::move(Collected);
  if (Result.Evidence.empty()) {
    Result.State = EngineBuildState::Unknown;
    return Result;
  }

  // Consistency check across all evidence items.
  UnrealEngineVersion Merged;
  bool HasMerged = false;
  bool HasBinaryEvidence = false;
  bool HasManifestEvidence = false;
  bool BinaryHasFullOrPatch = false;

  for (const auto &Ev : Result.Evidence) {
    if (isBinaryEvidenceKind(Ev.Kind)) {
      HasBinaryEvidence = true;
      if (Ev.Version.Patch.has_value())
        BinaryHasFullOrPatch = true;
    } else {
      HasManifestEvidence = true;
    }

    const auto &V = Ev.Version;
    if (!HasMerged) {
      Merged = V;
      HasMerged = true;
      continue;
    }

    if (V.Major != Merged.Major || V.Minor != Merged.Minor) {
      Result.Conflicts.push_back(
          "Version series conflict: " + Merged.formatVersion() + " vs " +
          V.formatVersion() + " (" + unrealEvidenceKindName(Ev.Kind).str() +
          ")");
    }
    if (V.Patch && Merged.Patch && *V.Patch != *Merged.Patch) {
      Result.Conflicts.push_back(
          "Patch version conflict: " + Merged.formatVersion() + " vs " +
          V.formatVersion() + " (" + unrealEvidenceKindName(Ev.Kind).str() +
          ")");
    } else if (V.Patch && !Merged.Patch) {
      Merged.Patch = V.Patch;
    }

    if (V.EngineVersion && Merged.EngineVersion &&
        *V.EngineVersion != *Merged.EngineVersion) {
      Result.Conflicts.push_back(
          "UE3 EngineVersion conflict: " + std::to_string(*Merged.EngineVersion) +
          " vs " + std::to_string(*V.EngineVersion) + " (" +
          unrealEvidenceKindName(Ev.Kind).str() + ")");
    } else if (V.EngineVersion && !Merged.EngineVersion) {
      Merged.EngineVersion = V.EngineVersion;
    }

    if (V.Changelist && Merged.Changelist &&
        *V.Changelist != *Merged.Changelist) {
      Result.Conflicts.push_back(
          "Changelist conflict: CL " + std::to_string(*Merged.Changelist) +
          " vs CL " + std::to_string(*V.Changelist) + " (" +
          unrealEvidenceKindName(Ev.Kind).str() + ")");
    } else if (V.Changelist && !Merged.Changelist) {
      Merged.Changelist = V.Changelist;
    }

    if (!V.Branch.empty() && !Merged.Branch.empty()) {
      const std::string B1 = canonicalizeBranch(Merged.Branch);
      const std::string B2 = canonicalizeBranch(V.Branch);
      if (B1 != B2) {
        Result.Conflicts.push_back("Branch conflict: " + B1 + " vs " + B2 +
                                   " (" +
                                   unrealEvidenceKindName(Ev.Kind).str() + ")");
      }
    } else if (!V.Branch.empty() && Merged.Branch.empty()) {
      Merged.Branch = V.Branch;
    }
  }

  // Check if a changelist matches a DIFFERENT official release's major.minor.patch.
  if (Merged.Changelist) {
    for (const auto &Row : kOfficialUnrealReleases) {
      if (Row.Changelist != *Merged.Changelist)
        continue;
      if (Row.Major != Merged.Major || Row.Minor != Merged.Minor ||
          (Merged.Patch && Row.Patch != *Merged.Patch)) {
        Result.Conflicts.push_back(
            "Changelist " + std::to_string(*Merged.Changelist) +
            " belongs to official release " + Row.Tag.str() +
            " but evidence claims " + Merged.formatVersion());
      }
    }
  }

  if (!Result.Conflicts.empty()) {
    Result.State = EngineBuildState::Conflict;
    return Result;
  }

  Result.Version = Merged;

  // Check UE3/UDK table conflicts when a UDK label/version/CL contradicts the table.
  if (Merged.Major == 3) {
    for (const auto &Row : kOfficialUDKReleases) {
      const bool SameLabel =
          !Merged.Branch.empty() && Merged.Branch == Row.Label;
      const bool SameEV =
          Merged.EngineVersion && *Merged.EngineVersion == Row.EngineVersion;
      const bool SameCL =
          Merged.Changelist && *Merged.Changelist == Row.Changelist;
      if (SameLabel && Merged.Changelist && !SameCL) {
        Result.Conflicts.push_back(
            "UDK label " + Merged.Branch + " expects changelist " +
            std::to_string(Row.Changelist) + " but evidence claims CL " +
            std::to_string(*Merged.Changelist));
      }
      if (SameLabel && Merged.EngineVersion && !SameEV) {
        Result.Conflicts.push_back(
            "UDK label " + Merged.Branch + " expects EngineVersion " +
            std::to_string(Row.EngineVersion) + " but evidence claims " +
            std::to_string(*Merged.EngineVersion));
      }
      if (SameCL && Merged.EngineVersion && !SameEV) {
        Result.Conflicts.push_back(
            "UDK changelist " + std::to_string(*Merged.Changelist) +
            " belongs to EngineVersion " + std::to_string(Row.EngineVersion) +
            " but evidence claims " + std::to_string(*Merged.EngineVersion));
      }
    }
    if (!Result.Conflicts.empty()) {
      Result.State = EngineBuildState::Conflict;
      Result.Version.reset();
      return Result;
    }
  }

  // Lookup in verified official release table.
  if (Merged.Major == 3) {
    Result.MatchedUDKRelease = lookupOfficialUDKRelease(
        Merged.Branch, Merged.EngineVersion, Merged.Changelist);
  } else if (Merged.Patch && Merged.Changelist) {
    Result.MatchedRelease = lookupOfficialUnrealRelease(
        Merged.Major, Merged.Minor, *Merged.Patch, *Merged.Changelist,
        Merged.Branch);
  }

  // State resolution:
  // - Exact: binary evidence matches an official release table row, OR
  //   consistent binary evidence + adjacent Build.version manifest.
  // - DeclaredOnly: manifest-only, or binary string/pattern with no table match
  //   and no corroborating manifest.
  if (HasBinaryEvidence &&
      (Result.MatchedRelease != nullptr || Result.MatchedUDKRelease != nullptr)) {
    Result.State = EngineBuildState::Exact;
  } else if (HasBinaryEvidence && HasManifestEvidence && Merged.Patch) {
    Result.State = EngineBuildState::Exact;
  } else {
    (void)BinaryHasFullOrPatch;
    Result.State = EngineBuildState::DeclaredOnly;
  }

  return Result;
}

json::Object unrealBuildIdentityToJSON(const UnrealBuildIdentity &Identity) {
  json::Object Out{{"engine", "unreal"},
                   {"state", engineBuildStateName(Identity.State).str()}};
  if (Identity.Version) {
    Out["version"] = Identity.Version->formatVersion();
    Out["major"] = Identity.Version->Major;
    Out["minor"] = Identity.Version->Minor;
    if (Identity.Version->Patch)
      Out["patch"] = *Identity.Version->Patch;
    if (Identity.Version->Changelist)
      Out["changelist"] = *Identity.Version->Changelist;
    if (Identity.Version->EngineVersion)
      Out["engine_version"] = *Identity.Version->EngineVersion;
    if (!Identity.Version->Branch.empty())
      Out["branch"] = Identity.Version->Branch;
  }
  if (Identity.MatchedRelease) {
    Out["official_release"] = Identity.MatchedRelease->Tag.str();
    Out["official_source"] = Identity.MatchedRelease->Source.str();
  } else if (Identity.MatchedUDKRelease) {
    Out["official_release"] = Identity.MatchedUDKRelease->Label.str();
    Out["official_source"] = Identity.MatchedUDKRelease->Source.str();
  }
  if (Identity.DeclaredBuildId)
    Out["declared_build_id"] = *Identity.DeclaredBuildId;
  if (!Identity.Conflicts.empty()) {
    json::Array Conflicts;
    for (const auto &C : Identity.Conflicts)
      Conflicts.push_back(C);
    Out["conflicts"] = std::move(Conflicts);
  }
  if (!Identity.ManifestError.empty())
    Out["manifest_error"] = Identity.ManifestError;
  if (!Identity.Evidence.empty()) {
    json::Array EvidenceArr;
    for (const auto &Ev : Identity.Evidence) {
      json::Object Item{{"kind", unrealEvidenceKindName(Ev.Kind).str()},
                        {"version", Ev.Version.formatVersion()}};
      if (Ev.Version.Patch)
        Item["patch"] = *Ev.Version.Patch;
      if (Ev.Version.Changelist)
        Item["changelist"] = *Ev.Version.Changelist;
      if (!Ev.Version.Branch.empty())
        Item["branch"] = Ev.Version.Branch;
      if (Ev.Kind != UnrealEvidenceKind::AdjacentBuildManifest) {
        Item["offset"] = hexU64(Ev.Offset);
        if (Ev.HasAddress)
          Item["va"] = hexU64(Ev.Address);
      }
      if (!Ev.BuildDate.empty())
        Item["build_date"] = Ev.BuildDate;
      if (!Ev.RawText.empty())
        Item["raw"] = Ev.RawText;
      if (!Ev.SourcePath.empty())
        Item["source_path"] = Ev.SourcePath;
      EvidenceArr.push_back(std::move(Item));
    }
    Out["evidence"] = std::move(EvidenceArr);
  }
  return Out;
}

std::string
formatUnrealBuildIdentitySummary(const UnrealBuildIdentity &Identity) {
  switch (Identity.State) {
  case EngineBuildState::Unknown:
    return {};
  case EngineBuildState::Conflict:
    return "Unreal Engine (conflict)";
  case EngineBuildState::DeclaredOnly:
  case EngineBuildState::Exact: {
    std::string Label = "Unreal Engine";
    if (Identity.Version) {
      Label += " " + Identity.Version->formatVersion();
      if (Identity.Version->Changelist)
        Label += " CL " + std::to_string(*Identity.Version->Changelist);
    }
    Label += Identity.State == EngineBuildState::Exact ? " (exact)"
                                                       : " (declared only)";
    return Label;
  }
  }
  return {};
}

} // namespace neverd::object
