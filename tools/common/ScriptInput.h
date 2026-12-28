//===- ScriptInput.h - Recognize source and VM inputs -----------*- C++ -*-===//
//
//                         NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// Route a short file probe without loading or executing the input. The
/// selected reader still validates the complete file.
//===----------------------------------------------------------------------===//

#ifndef NEVERD_TOOLS_COMMON_SCRIPTINPUT_H
#define NEVERD_TOOLS_COMMON_SCRIPTINPUT_H

#include "web/ResourceLimits.h"

#include "neverd/analysis/PythonVersions.h"
#include "neverd/support/ByteScan.h"
#include "neverd/support/ProjectDatabase.h"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <initializer_list>
#include <string_view>

namespace neverd::script {
enum class Kind { None, Lua, Java, Python, Wasm, Cil, Web };
enum class Binary { Unknown, Elf, Pe, MachO, Dex, Wasm };

struct Input {
  Kind Reader = Kind::None;
  Binary Format = Binary::Unknown;
};

inline constexpr std::size_t kHeadBytes = 8;
inline constexpr std::size_t kPackageTailBytes = 88;
inline constexpr std::size_t kLegacyPackageTailBytes = 24;

namespace detail {
inline constexpr std::uint32_t le16(const char *P) {
  return static_cast<unsigned char>(P[0]) |
         (static_cast<unsigned char>(P[1]) << 8);
}

inline constexpr std::uint32_t le32(const char *P) {
  return le16(P) | (le16(P + 2) << 16);
}

/// Probe only the CLI header (ECMA-335 II.25.3.3). The SDK's CIL metadata
/// reader owns the tables, streams and method bodies. No LLVM dependency.
template <class ReadAt> bool hasCliHeader(ReadAt Read) {
  char Offset[4];
  if (!Read(0x3c, Offset, sizeof(Offset)))
    return false;
  const std::uint64_t Nt = le32(Offset);
  // Signature, COFF header and the optional header through CLR directory 14.
  // PE32+ moves the directory table from byte 96 to 112.
  char Header[24 + 112 + 15 * 8];
  if (Nt < 64 || !Read(Nt, Header, sizeof(Header)) ||
      std::memcmp(Header, "PE\0\0", 4))
    return false;
  const auto SectionCount = le16(Header + 6);
  const auto OptionalSize = le16(Header + 20);
  const auto *Optional = Header + 24;
  const auto Magic = le16(Optional);
  const unsigned Directory = Magic == 0x10b ? 96 : Magic == 0x20b ? 112 : 0;
  if (!Directory || OptionalSize < Directory + 15 * 8)
    return false;
  const auto Count = le32(Optional + Directory - 4);
  const auto *Clr = Optional + Directory + 14 * 8;
  const auto Rva = le32(Clr);
  const auto Bytes = le32(Clr + 4);
  if (Count < 15 || Count > (OptionalSize - Directory) / 8 || !Rva ||
      Bytes < 72)
    return false;

  // A PE image has at most 96 sections. Read the table once, then only the
  // CLI header mapped by the section containing the directory's RVA.
  constexpr unsigned SectionBytes = 40, MaxSections = 96;
  char Sections[MaxSections * SectionBytes];
  if (!SectionCount || SectionCount > MaxSections ||
      !Read(Nt + 24 + OptionalSize, Sections, SectionCount * SectionBytes))
    return false;
  for (unsigned I = 0; I < SectionCount; ++I) {
    const auto *Section = Sections + I * SectionBytes;
    const auto Start = le32(Section + 12);
    const auto FileBytes = le32(Section + 16);
    if (Rva < Start || Rva - Start >= std::max(le32(Section + 8), FileBytes))
      continue;
    const std::uint64_t Into = Rva - Start;
    char Cli[72];
    if (Into + Bytes > FileBytes ||
        !Read(le32(Section + 20) + Into, Cli, sizeof(Cli)))
      return false;
    return le32(Cli) >= sizeof(Cli) && le32(Cli) <= Bytes;
  }
  return false;
}

inline constexpr Input classifyHead(std::string_view Head,
                                    std::string_view Suffix) {
  if (Head.starts_with("\x1bLua") || Head.starts_with("\x1bLJ"))
    return {Kind::Lua};
  const auto Byte = [Head](std::size_t I) -> std::uint32_t {
    return static_cast<unsigned char>(Head[I]);
  };
  if (Head.starts_with(std::string_view("PYZ\0", 4)) ||
      (Head.size() >= 4 && python::versionFromMagic(detail::le32(Head.data()))))
    return {Kind::Python};

  // A universal Mach-O shares the class signature. Its architecture count
  // occupies the bytes of the class's minor and major (45+) versions.
  if (Head.starts_with("\xca\xfe\xba\xbe")) {
    if (Head.size() >= kHeadBytes && ((Byte(6) << 8) | Byte(7)) >= 45)
      return {Kind::Java};
    return {.Format = Binary::MachO};
  }
  // An image wins over a misleading source suffix or an embedded package.
  if (Head.starts_with("\x7f"
                       "ELF"))
    return {.Format = Binary::Elf};
  if (Head.starts_with("MZ"))
    return {.Format = Binary::Pe};
  if (Head.starts_with("\xcf\xfa\xed\xfe") ||
      Head.starts_with("\xce\xfa\xed\xfe") ||
      Head.starts_with("\xfe\xed\xfa\xcf") ||
      Head.starts_with("\xfe\xed\xfa\xce"))
    return {.Format = Binary::MachO};
  if (Head.starts_with("dex\n"))
    return {.Format = Binary::Dex};
  if (Head.starts_with(std::string_view("\0asm", 4))) {
    const bool Module =
        Head.size() >= kHeadBytes && detail::le32(Head.data() + 4) == 1;
    return {Module ? Kind::Wasm : Kind::None, Binary::Wasm};
  }

  // Generic ZIP and Android packages are not JARs.
  if (Suffix == "jar" || Suffix == "class" || Suffix == "java")
    return {Kind::Java};
  if (Suffix == "lua" || Suffix == "luac" || Suffix == "luau")
    return {Kind::Lua};
  if (Suffix == "py" || Suffix == "pyc" || Suffix == "pyz")
    return {Kind::Python};
  return {};
}
} // namespace detail

/// Lowercase, without the dot. Exclude ambiguous .ts and .json inputs.
inline constexpr std::string_view webSourceDialect(std::string_view Suffix) {
  if (Suffix == "js" || Suffix == "mjs" || Suffix == "cjs")
    return "JavaScript";
  if (Suffix == "html" || Suffix == "htm")
    return "HTML";
  if (Suffix == "css")
    return "CSS";
  if (Suffix == "jsx")
    return "JSX";
  if (Suffix == "tsx")
    return "TSX";
  return {};
}

/// Suffix is ASCII lowercase without the dot. Head holds the first
/// kHeadBytes or the whole file when shorter. ReadAt
/// receives a file offset, a writable char buffer and its byte count. Return
/// true only for a complete read. Ranges are checked here before the call.
template <class ReadAt>
Input probe(std::string_view Head, std::string_view Suffix, std::uint64_t Size,
            ReadAt Read) {
  const auto ReadRange = [&](std::uint64_t Offset, char *Out,
                             std::size_t Length) {
    return Offset <= Size && Length <= Size - Offset &&
           Read(Offset, Out, Length);
  };
  // Saved projects are not source files, including a stamped SQLite file
  // whose extension has changed. The workbench owns the database badge.
  if (Suffix == std::string_view(project_database::Extension).substr(1))
    return {};
  constexpr std::string_view Sqlite(project_database::SqliteMagic,
                                    sizeof(project_database::SqliteMagic));
  if (Head.starts_with(Sqlite.substr(0, kHeadBytes))) {
    char Rest[Sqlite.size() - kHeadBytes];
    if (ReadRange(kHeadBytes, Rest, sizeof(Rest)) &&
        std::string_view(Rest, sizeof(Rest)) == Sqlite.substr(kHeadBytes))
      return {};
  }
  auto Result = detail::classifyHead(Head, Suffix);
  if (Result.Format == Binary::Pe && detail::hasCliHeader(ReadRange))
    Result.Reader = Kind::Cil;
  if (Result.Reader != Kind::None || Result.Format != Binary::Unknown)
    return Result;
  if (Suffix == "pkg" && Size >= kLegacyPackageTailBytes) {
    char Tail[kPackageTailBytes];
    const auto Length =
        std::size_t(std::min<std::uint64_t>(Size, sizeof(Tail)));
    if (!ReadRange(Size - Length, Tail, Length))
      return {};
    // A .pkg can also be a macOS installer. Match only the two PyInstaller
    // cookie positions, not an arbitrary embedded signature.
    for (const auto Bytes : {kPackageTailBytes, kLegacyPackageTailBytes})
      if (Length >= Bytes && std::string_view(Tail + Length - Bytes, Bytes)
                                 .starts_with("MEI\x0c\x0b\x0a\x0b\x0e"))
        return {Kind::Python};
  }
  if (!webSourceDialect(Suffix).empty() && Size) {
    // This is only a routing hint. The Web reader validates the whole text.
    char Sample[limits::web_tool::kWebInputProbeBytes];
    const auto Length =
        std::size_t(std::min<std::uint64_t>(Size, sizeof(Sample)));
    if (!ReadRange(0, Sample, Length))
      return {};
    for (unsigned char C : std::string_view(Sample, Length))
      if ((strings::detail::isNulOrControl(C) && C != '\f') || C >= 0xf5 ||
          C == 0xc0 || C == 0xc1)
        return {};
    return {Kind::Web};
  }
  return {};
}

inline Kind identifyFile(std::string_view Bytes, std::string_view Suffix) {
  return probe(Bytes.substr(0, kHeadBytes), Suffix, Bytes.size(),
               [Bytes](std::uint64_t Offset, char *Out, std::size_t Length) {
                 std::memcpy(Out, Bytes.data() + Offset, Length);
                 return true;
               })
      .Reader;
}
} // namespace neverd::script

#endif // NEVERD_TOOLS_COMMON_SCRIPTINPUT_H
