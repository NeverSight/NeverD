//===- PlayStationPackages.cpp - PARAM.SFO and PlayStation packages -------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// The Object Inspector's reports of a PARAM.SFO, the typed values a
/// PlayStation title describes itself with, and of the packages the
/// PlayStation 3, PSP and PS Vita (magic "\x7FPKG") and the PlayStation 4
/// ("\x7FCNT") install from, as their public descriptions give them: the
/// layouts of PARAM.SFO and of the PlayStation 3 package as RPCS3 reads them
/// (rpcs3/Loader/PSF.cpp, rpcs3/Crypto/unpkg.cpp), that of the PlayStation 4
/// package as LibOrbisPkg does (LibOrbisPkg/PKG/PkgReader.cs).
///
/// A package's header and metadata are stored in the clear. A PlayStation
/// 3 package's entry table and files are encrypted: a debug package's with a
/// key stream derived from its header alone, which this reader applies; a
/// retail package's under the console's keys, which it does not hold. A
/// PlayStation 4 package's entries each say whether they are encrypted, and
/// those stored in the clear (its PARAM.SFO and pictures among them) are
/// read and extracted.
//===----------------------------------------------------------------------===//

#include "ObjectInspectorInternal.h"

#include "neverd/object/Limits.h"

#include "llvm/ADT/STLExtras.h"
#include "llvm/ADT/StringExtras.h"
#include "llvm/Support/Endian.h"
#include "llvm/Support/SHA1.h"

#include <array>
#include <cstring>
#include <optional>
#include <string>
#include <vector>

using namespace llvm;
using llvm::support::endian::read16be;
using llvm::support::endian::read16le;
using llvm::support::endian::read32be;
using llvm::support::endian::read32le;
using llvm::support::endian::read64be;

namespace neverd::object {
namespace {

constexpr char kSFOMagic[] = {'\0', 'P', 'S', 'F'};
constexpr char kPKGMagic[] = {'\x7F', 'P', 'K', 'G'};
constexpr char kCNTMagic[] = {'\x7F', 'C', 'N', 'T'};

Error failed(const Twine &Message) {
  return createStringError(inconvertibleErrorCode(), Message);
}

bool startsWith(StringRef File, const char (&Magic)[4]) {
  return File.size() >= 4 && std::memcmp(File.data(), Magic, 4) == 0;
}

bool fits(StringRef File, uint64_t At, uint64_t Size) {
  return At <= File.size() && File.size() - At >= Size;
}

// Text a fixed field holds up to its first NUL.
std::string fieldText(StringRef File, uint64_t At, uint64_t Size) {
  return File.substr(At, Size)
      .take_until([](char C) { return C == '\0'; })
      .str();
}

// Bytes as text when they are printable, else in hexadecimal.
std::string shown(StringRef Bytes) {
  if (!Bytes.empty() && all_of(Bytes, [](char C) { return isPrint(C); }))
    return Bytes.str();
  return toHex(Bytes.take_front(object::limits::kMaxFieldBytes / 2),
               /*LowerCase=*/true);
}

// --- PARAM.SFO -----------------------------------------------------------

struct SFOValue {
  std::string Key;
  uint16_t Format = 0;
  uint32_t Used = 0, Room = 0;
  // Where the value starts in the file.
  uint64_t At = 0;
  std::string Text;
  std::optional<uint32_t> Number;
};

// The values of the PARAM.SFO \p File holds from \p Base, and in \p Problems
// those it could not read.
Expected<std::vector<SFOValue>> readSFO(StringRef File, uint64_t Base,
                                        std::vector<std::string> &Problems) {
  constexpr unsigned kHeaderBytes = 0x14, kIndexBytes = 16;
  if (!fits(File, Base, kHeaderBytes) ||
      std::memcmp(File.data() + Base, kSFOMagic, 4) != 0)
    return failed("no PARAM.SFO header");
  const auto *H = reinterpret_cast<const uint8_t *>(File.data() + Base);
  const uint32_t Keys = read32le(H + 0x08), Data = read32le(H + 0x0C);
  const uint32_t Count = read32le(H + 0x10);
  const uint64_t Size = File.size() - Base;
  if (Count > object::limits::kMaxSFOValues ||
      kHeaderBytes + uint64_t(Count) * kIndexBytes > Keys || Keys > Size ||
      Data > Size)
    return failed("the PARAM.SFO's tables (" + Twine(Count) +
                  " values, keys at " + Twine(Keys) + ", data at " +
                  Twine(Data) + ") do not fit its " + Twine(Size) + " bytes");
  // The keys end where the data starts when it follows them.
  const uint64_t KeysEnd = Data > Keys ? Data : Size;
  std::vector<SFOValue> Values;
  for (uint32_t K = 0; K < Count; ++K) {
    const uint8_t *E = H + kHeaderBytes + K * kIndexBytes;
    SFOValue V;
    const uint64_t KeyAt = uint64_t(Keys) + read16le(E);
    V.Format = read16le(E + 2);
    V.Used = read32le(E + 4);
    V.Room = read32le(E + 8);
    const uint64_t ValueAt = uint64_t(Data) + read32le(E + 12);
    if (KeyAt >= KeysEnd) {
      Problems.push_back("value " + std::to_string(K) +
                         "'s key lies past the key table");
      continue;
    }
    const StringRef KeyText = File.substr(Base + KeyAt, KeysEnd - KeyAt);
    if (!KeyText.contains('\0')) {
      Problems.push_back("value " + std::to_string(K) + "'s key has no end");
      continue;
    }
    V.Key = KeyText.take_until([](char C) { return C == '\0'; }).str();
    if (V.Used > V.Room || ValueAt > Size || Size - ValueAt < V.Room) {
      Problems.push_back(V.Key + "'s " + std::to_string(V.Used) + " of " +
                         std::to_string(V.Room) +
                         " bytes do not fit the data table");
      continue;
    }
    V.At = Base + ValueAt;
    const StringRef Bytes = File.substr(V.At, V.Used);
    switch (V.Format) {
    case 0x0404: // a 32-bit number
      if (V.Used != 4) {
        Problems.push_back(V.Key + " is a number of " + std::to_string(V.Used) +
                           " bytes, not 4");
        continue;
      }
      V.Number = read32le(Bytes.data());
      V.Text = std::to_string(*V.Number);
      break;
    case 0x0204: // UTF-8 text that a NUL ends
      V.Text = Bytes.take_until([](char C) { return C == '\0'; }).str();
      break;
    case 0x0004: // bytes of a special form, no NUL at their end
      V.Text = toHex(Bytes.take_front(object::limits::kMaxFieldBytes / 2),
                     /*LowerCase=*/true);
      break;
    default:
      Problems.push_back(V.Key + " has the unknown format " + hex(V.Format));
      V.Text = toHex(Bytes.take_front(object::limits::kMaxFieldBytes / 2),
                     /*LowerCase=*/true);
      break;
    }
    Values.push_back(std::move(V));
  }
  return Values;
}

StringRef sfoFormatName(uint16_t Format) {
  switch (Format) {
  case 0x0404:
    return "32-bit number";
  case 0x0204:
    return "UTF-8 text";
  case 0x0004:
    return "bytes";
  default:
    return "unknown format";
  }
}

void addSFOValues(StringRef File, uint64_t Base, StringRef Prefix,
                  Report &Out) {
  std::vector<std::string> Problems;
  Expected<std::vector<SFOValue>> Values = readSFO(File, Base, Problems);
  if (!Values) {
    Out.diagnostic("sfo.invalid", toString(Values.takeError()));
    return;
  }
  for (const std::string &Problem : Problems)
    Out.diagnostic("sfo.value_invalid", Problem);
  for (const SFOValue &V : *Values) {
    Field Row{(Prefix + V.Key).str(), V.Key, V.Text,
              sfoFormatName(V.Format).str() + ", " + std::to_string(V.Used) +
                  " of " + std::to_string(V.Room) + " bytes"};
    Row.Encoding = Out.fileSpan(V.At, V.Used);
    Row.Evidence = json::Object{{"format", hex(V.Format)}};
    if (V.Number)
      Row.NumericValue = *V.Number;
    Out.add(std::move(Row));
  }
}

// --- PlayStation 3, PSP and PS Vita packages -------------------------------

StringRef ps3ContentType(uint32_t Type) {
  switch (Type) {
  case 0x04:
    return "game data";
  case 0x05:
    return "game";
  case 0x06:
    return "PlayStation emulator title";
  case 0x07:
    return "PC Engine title";
  case 0x09:
    return "theme";
  case 0x0A:
    return "widget";
  case 0x0B:
    return "license";
  case 0x0C:
    return "system (VSH) module";
  case 0x0D:
    return "PSN avatar";
  case 0x0E:
    return "PSP go title";
  case 0x0F:
    return "minis title";
  case 0x10:
    return "NEOGEO title";
  case 0x11:
    return "virtual memory card";
  case 0x12:
    return "PlayStation 2 classic";
  case 0x14:
    return "PSP remastered title";
  case 0x15:
    return "PS Vita game data";
  case 0x16:
    return "PS Vita additional content";
  case 0x17:
    return "PS Vita live area";
  case 0x18:
    return "PlayStation Mobile title";
  case 0x19:
    return "web TV title";
  case 0x1A:
    return "PlayStation 4 game data";
  case 0x1B:
    return "PlayStation 4 additional content";
  case 0x1C:
    return "PlayStation 4 additional license";
  case 0x1D:
    return "PlayStation Mobile Unity title";
  case 0x1E:
    return "PlayStation 4 delta patch";
  case 0x1F:
    return "PS Vita theme";
  case 0x20:
    return "PlayStation 5 game data";
  default:
    return "";
  }
}

std::string ps3PackageFlags(uint32_t Flags) {
  static const std::pair<uint32_t, StringRef> Names[] = {
      {0x2, "EBOOT"},
      {0x4, "license required"},
      {0x8, "HDD or memory card"},
      {0x10, "patch"},
      {0x40, "renames its directory"},
      {0x80, "EDAT"},
      {0x200, "emulator"},
      {0x400, "system module"},
      {0x800, "disc bound"},
      {0x2000, "PS Vita card"},
      {0x4000, "PS Vita non-game"}};
  std::string Out;
  for (const auto &[Bit, Name] : Names)
    if (Flags & Bit)
      Out += (Out.empty() ? "" : ", ") + Name.str();
  return Out;
}

std::string versionText(const uint8_t *Bytes, unsigned Count) {
  std::string Out;
  for (unsigned K = 0; K < Count; ++K) {
    if (K)
      Out += '.';
    Out += toHex(ArrayRef<uint8_t>(Bytes[K]), /*LowerCase=*/true);
  }
  return Out;
}

// A debug package's key stream for the data area's 16-byte block \p Block:
// the first 16 bytes of the SHA-1 of the header's QA digest, each half
// twice, then zeros and the block's number, in big-endian 64-bit words.
std::array<uint8_t, 16> debugKeyStream(StringRef File, uint64_t Block) {
  std::array<uint8_t, 64> Input{};
  std::memcpy(Input.data(), File.data() + 0x60, 8);
  std::memcpy(Input.data() + 8, File.data() + 0x60, 8);
  std::memcpy(Input.data() + 16, File.data() + 0x68, 8);
  std::memcpy(Input.data() + 24, File.data() + 0x68, 8);
  support::endian::write64be(Input.data() + 56, Block);
  const std::array<uint8_t, 20> Digest = SHA1::hash(Input);
  std::array<uint8_t, 16> Stream;
  std::copy_n(Digest.begin(), 16, Stream.begin());
  return Stream;
}

struct PS3Package {
  bool Debug = false;
  uint16_t Platform = 0;
  uint64_t DataOffset = 0, DataSize = 0;
  uint32_t FileCount = 0;
};

// \p Size bytes of a debug package's data area from \p At, in the clear.
Expected<std::vector<uint8_t>> debugData(StringRef File, const PS3Package &P,
                                         uint64_t At, uint64_t Size) {
  if (At > P.DataSize || P.DataSize - At < Size ||
      !fits(File, P.DataOffset + At, Size))
    return failed("bytes " + Twine(At) + "+" + Twine(Size) +
                  " lie past the package's data");
  std::vector<uint8_t> Out(Size);
  for (uint64_t K = 0; K < Size;) {
    const uint64_t Offset = At + K;
    const std::array<uint8_t, 16> Stream = debugKeyStream(File, Offset / 16);
    for (uint64_t B = Offset % 16; B < 16 && K < Size; ++B, ++K)
      Out[K] = uint8_t(File[P.DataOffset + At + K]) ^ Stream[B];
  }
  return Out;
}

struct PS3Entry {
  std::string Name;
  uint64_t Offset = 0, Size = 0;
  uint32_t Type = 0;
};

StringRef ps3EntryType(uint32_t Type) {
  switch (Type & 0xFF) {
  case 1:
    return "NPDRM file";
  case 2:
    return "NPDRM EDAT file";
  case 3:
    return "file";
  case 4:
  case 0x12:
    return "directory";
  case 9:
    return "SDAT file";
  default:
    return "entry";
  }
}

// The entries of a debug package, from its decrypted entry table.
Expected<std::vector<PS3Entry>> ps3Entries(StringRef File,
                                           const PS3Package &P) {
  if (P.FileCount > object::limits::kMaxPackageEntries)
    return failed("the package lists " + Twine(P.FileCount) +
                  " entries, more than " +
                  Twine(object::limits::kMaxPackageEntries));
  Expected<std::vector<uint8_t>> Table =
      debugData(File, P, 0, uint64_t(P.FileCount) * 0x20);
  if (!Table)
    return Table.takeError();
  std::vector<PS3Entry> Entries;
  for (uint32_t K = 0; K < P.FileCount; ++K) {
    const uint8_t *E = Table->data() + K * 0x20;
    PS3Entry Entry;
    const uint32_t NameAt = read32be(E), NameSize = read32be(E + 4);
    Entry.Offset = read64be(E + 8);
    Entry.Size = read64be(E + 16);
    Entry.Type = read32be(E + 24);
    if (NameSize > object::limits::kMaxFieldBytes)
      return failed("entry " + Twine(K) + "'s name is " + Twine(NameSize) +
                    " bytes");
    Expected<std::vector<uint8_t>> Name = debugData(File, P, NameAt, NameSize);
    if (!Name)
      return Name.takeError();
    Entry.Name =
        toStringRef(*Name).take_until([](char C) { return C == '\0'; }).str();
    Entries.push_back(std::move(Entry));
  }
  return Entries;
}

Expected<PS3Package> ps3Package(StringRef File) {
  if (File.size() < 0x80)
    return failed("the package is shorter than its header");
  const auto *H = reinterpret_cast<const uint8_t *>(File.data());
  PS3Package P;
  P.Debug = read16be(H + 4) == 0x0000;
  P.Platform = read16be(H + 6);
  P.FileCount = read32be(H + 0x14);
  P.DataOffset = read64be(H + 0x20);
  P.DataSize = read64be(H + 0x28);
  return P;
}

Error inspectPS3Package(StringRef File, Report &Out) {
  Expected<PS3Package> P = ps3Package(File);
  if (!P)
    return P.takeError();
  const auto *H = reinterpret_cast<const uint8_t *>(File.data());
  const uint16_t Type = read16be(H + 4);
  Out.Summary["format"] = "ps-pkg";
  Out.Summary["profile"] = P->Platform == 2 ? "psp-vita" : "ps3";
  Out.Summary["file_kind"] = "container";
  Out.Summary["content_id"] = fieldText(File, 0x30, 0x30);
  Out.Summary["build"] = Type == 0x8000 ? "retail"
                         : P->Debug     ? "debug"
                                        : hex(Type);
  Out.tables({{"headers", "Headers"},
              {"metadata", "Metadata"},
              {"entries", "Entries"}});
  constexpr StringLiteral kBig = "big";
  if (Out.wants("headers")) {
    Out.field("pkg.type", "pkg_type", Type, H + 4, 2, kBig,
              Type == 0x8000 ? "Retail package"
              : P->Debug     ? "Debug package"
                             : "Package of an unknown build");
    Out.field("pkg.platform", "pkg_platform", P->Platform, H + 6, 2, kBig,
              P->Platform == 1   ? "PlayStation 3"
              : P->Platform == 2 ? "PSP or PS Vita"
                                 : "Unknown platform");
    Out.field("pkg.meta_offset", "meta_offset", read32be(H + 8), H + 8, 4, kBig,
              "Metadata offset");
    Out.field("pkg.meta_count", "meta_count", read32be(H + 0xC), H + 0xC, 4,
              kBig, "Metadata packets");
    Out.field("pkg.meta_size", "meta_size", read32be(H + 0x10), H + 0x10, 4,
              kBig, "Metadata size");
    Out.field("pkg.file_count", "file_count", P->FileCount, H + 0x14, 4, kBig,
              "Entries of the encrypted entry table");
    Out.field("pkg.pkg_size", "pkg_size", read64be(H + 0x18), H + 0x18, 8, kBig,
              "Package size");
    Out.field("pkg.data_offset", "data_offset", P->DataOffset, H + 0x20, 8,
              kBig, "Encrypted data offset");
    Out.field("pkg.data_size", "data_size", P->DataSize, H + 0x28, 8, kBig,
              "Encrypted data size");
    Field Content{"pkg.content_id", "content_id", fieldText(File, 0x30, 0x30),
                  "Content id"};
    Content.Encoding = Out.fileSpan(0x30, 0x30);
    Out.add(std::move(Content));
    Field Digest{"pkg.qa_digest", "qa_digest",
                 toHex(File.substr(0x60, 16), true), "QA digest"};
    Digest.Encoding = Out.fileSpan(0x60, 16);
    Out.add(std::move(Digest));
  }
  if (read64be(H + 0x18) != File.size())
    Out.diagnostic("pkg.size_mismatch", "the header says the package is " +
                                            std::to_string(read64be(H + 0x18)) +
                                            " bytes; the file "
                                            "is " +
                                            std::to_string(File.size()));
  if (Out.wants("metadata")) {
    const uint64_t Start = read32be(H + 8), Count = read32be(H + 0xC),
                   Size = read32be(H + 0x10);
    if (!fits(File, Start, Size) ||
        Count > object::limits::kMaxPackageEntries) {
      Out.diagnostic("pkg.metadata_invalid", "the metadata runs past the file");
    } else {
      uint64_t At = Start;
      for (uint64_t K = 0; K < Count; ++K) {
        if (At + 8 > Start + Size) {
          Out.diagnostic("pkg.metadata_invalid", "metadata packet " +
                                                     std::to_string(K) +
                                                     " runs past the metadata");
          break;
        }
        const uint32_t Id = read32be(H + At), Bytes = read32be(H + At + 4);
        const uint64_t Value = At + 8;
        if (Bytes > Start + Size - Value) {
          Out.diagnostic("pkg.metadata_invalid",
                         "metadata packet " + std::to_string(K) + " (" +
                             hex(Id) + ") runs past the metadata");
          break;
        }
        const uint8_t *V = H + Value;
        std::string Name = "packet " + hex(Id), Text, Description;
        switch (Id) {
        case 1:
          Name = "DRM type";
          break;
        case 2:
          Name = "content type";
          if (Bytes == 4)
            Description = ps3ContentType(read32be(V)).str();
          break;
        case 3:
          Name = "package flags";
          if (Bytes == 4)
            Description = ps3PackageFlags(read32be(V));
          break;
        case 4:
          Name = "package size";
          if (Bytes == 8)
            Text = std::to_string(read64be(V));
          break;
        case 5:
          Name = "revision";
          if (Bytes == 4)
            Text = "make_package_npdrm " + versionText(V, 2) + ", version " +
                   versionText(V + 2, 2);
          break;
        case 6:
          Name = "title id";
          Text = fieldText(File, Value, Bytes);
          break;
        case 7:
          Name = "QA digest";
          break;
        case 8:
          Name = "software revision";
          if (Bytes == 8)
            Text = "firmware " + versionText(V + 1, 3) + ", version " +
                   versionText(V + 4, 2) + ", app version " +
                   versionText(V + 6, 2);
          break;
        case 0xA:
          Name = "install directory";
          if (Bytes > 8)
            Text = fieldText(File, Value + 8, Bytes - 8);
          break;
        default:
          break;
        }
        if (Text.empty())
          Text = Bytes == 4   ? hex(read32be(V))
                 : Bytes == 8 ? hex(read64be(V))
                              : shown(File.substr(Value, Bytes));
        Field Row{"pkg.metadata." + std::to_string(K), Name, Text,
                  Description.empty() ? "Metadata packet " + hex(Id)
                                      : Description};
        Row.Encoding = Out.fileSpan(Value, Bytes);
        Out.add(std::move(Row));
        At = Value + Bytes;
      }
    }
  }
  if (Out.wants("entries")) {
    if (!P->Debug) {
      Out.diagnostic("pkg.entries_encrypted",
                     "a retail package's entry table and files are encrypted "
                     "under the console's keys, which this reader does not "
                     "hold");
      return Error::success();
    }
    Expected<std::vector<PS3Entry>> Entries = ps3Entries(File, *P);
    if (!Entries) {
      Out.diagnostic("pkg.entries_invalid", toString(Entries.takeError()));
      return Error::success();
    }
    uint64_t Index = 0;
    for (const PS3Entry &E : *Entries) {
      const bool Directory = (E.Type & 0xFF) == 4 || (E.Type & 0xFF) == 0x12;
      Field Row{"pkg.entry." + std::to_string(Index), E.Name,
                Directory ? std::string() : hex(E.Size),
                ps3EntryType(E.Type).str() + ", type " + hex(E.Type)};
      Row.Evidence = json::Object{{"index", Index++},
                                  {"data_offset", P->DataOffset + E.Offset}};
      if (Directory)
        Row.Status = "directory";
      else
        Row.Evidence["extract_member"] = E.Name;
      Out.add(std::move(Row));
    }
  }
  return Error::success();
}

// --- PlayStation 4 packages -------------------------------------------------

// The name the public descriptions give an entry id.
std::string ps4EntryName(uint32_t Id) {
  static const std::pair<uint32_t, StringRef> Names[] = {
      {0x0001, "DIGESTS"},
      {0x0010, "ENTRY_KEYS"},
      {0x0020, "IMAGE_KEY"},
      {0x0080, "GENERAL_DIGESTS"},
      {0x0100, "METAS"},
      {0x0200, "ENTRY_NAMES"},
      {0x0400, "LICENSE_DAT"},
      {0x0401, "LICENSE_INFO"},
      {0x0402, "NPTITLE_DAT"},
      {0x0403, "NPBIND_DAT"},
      {0x0404, "SELFINFO_DAT"},
      {0x0406, "IMAGEINFO_DAT"},
      {0x0407, "TARGET_DELTAINFO_DAT"},
      {0x0408, "ORIGIN_DELTAINFO_DAT"},
      {0x0409, "PSRESERVED_DAT"},
      {0x1000, "PARAM_SFO"},
      {0x1001, "PLAYGO_CHUNK_DAT"},
      {0x1002, "PLAYGO_CHUNK_SHA"},
      {0x1003, "PLAYGO_MANIFEST_XML"},
      {0x1004, "PRONUNCIATION_XML"},
      {0x1005, "PRONUNCIATION_SIG"},
      {0x1006, "PIC1_PNG"},
      {0x1007, "PUBTOOLINFO_DAT"},
      {0x1008, "APP_PLAYGO_CHUNK_DAT"},
      {0x1009, "APP_PLAYGO_CHUNK_SHA"},
      {0x100A, "APP_PLAYGO_MANIFEST_XML"},
      {0x100B, "SHAREPARAM_JSON"},
      {0x100C, "SHAREOVERLAYIMAGE_PNG"},
      {0x100D, "SAVE_DATA_PNG"},
      {0x100E, "SHAREPRIVACYGUARDIMAGE_PNG"},
      {0x1200, "ICON0_PNG"},
      {0x1220, "PIC0_PNG"},
      {0x1240, "SND0_AT9"},
      {0x1260, "CHANGEINFO_XML"},
      {0x1280, "ICON0_DDS"},
      {0x12A0, "PIC0_DDS"},
      {0x12C0, "PIC1_DDS"}};
  for (const auto &[Value, Name] : Names)
    if (Value == Id)
      return Name.str();
  const auto Numbered = [&](StringRef Stem, uint32_t First, unsigned N,
                            StringRef Kind) -> std::optional<std::string> {
    if (Id < First || Id >= First + N)
      return std::nullopt;
    const unsigned K = Id - First;
    return (Stem + (K < 10 ? "0" : "") + Twine(K) + Kind).str();
  };
  for (auto Found : {Numbered("ICON0_", 0x1201, 31, "_PNG"),
                     Numbered("PIC1_", 0x1241, 31, "_PNG"),
                     Numbered("CHANGEINFO_", 0x1261, 31, "_XML"),
                     Numbered("ICON0_", 0x1281, 31, "_DDS"),
                     Numbered("PIC1_", 0x12C1, 31, "_DDS"),
                     Numbered("TROPHY", 0x1400, 100, "_TRP")})
    if (Found)
      return *Found;
  if (Id >= 0x1600 && Id < 0x160A)
    return "KEYMAP_RP_" + std::to_string(Id - 0x1600 + 1);
  return "";
}

struct PS4Entry {
  uint32_t Id = 0, NameAt = 0, Flags1 = 0, Flags2 = 0;
  uint64_t Offset = 0, Size = 0;
  std::string Name;
  bool encrypted() const { return Flags1 & 0x80000000u; }
};

Expected<std::vector<PS4Entry>> ps4Entries(StringRef File) {
  if (File.size() < 0x440)
    return failed("the package is shorter than its header");
  const auto *H = reinterpret_cast<const uint8_t *>(File.data());
  const uint32_t Count = read32be(H + 0x10), Table = read32be(H + 0x18);
  if (Count > object::limits::kMaxPackageEntries ||
      !fits(File, Table, uint64_t(Count) * 0x20))
    return failed("the entry table of " + Twine(Count) + " entries at " +
                  Twine(Table) + " runs past the file");
  std::vector<PS4Entry> Entries;
  for (uint32_t K = 0; K < Count; ++K) {
    const uint8_t *E = H + Table + K * 0x20;
    PS4Entry Entry;
    Entry.Id = read32be(E);
    Entry.NameAt = read32be(E + 4);
    Entry.Flags1 = read32be(E + 8);
    Entry.Flags2 = read32be(E + 12);
    Entry.Offset = read32be(E + 16);
    Entry.Size = read32be(E + 20);
    Entries.push_back(Entry);
  }
  // The names of ENTRY_NAMES, where it is stored in the clear.
  const auto Names = find_if(Entries, [](const PS4Entry &E) {
    return E.Id == 0x200 && !E.encrypted();
  });
  for (PS4Entry &E : Entries) {
    if (Names != Entries.end() && E.NameAt && E.NameAt < Names->Size &&
        fits(File, Names->Offset, Names->Size))
      E.Name = File.substr(Names->Offset + E.NameAt, Names->Size - E.NameAt)
                   .take_until([](char C) { return C == '\0'; })
                   .str();
    if (E.Name.empty())
      E.Name = ps4EntryName(E.Id);
    if (E.Name.empty())
      E.Name = "entry " + hex(E.Id);
  }
  return Entries;
}

StringRef ps4ContentType(uint32_t Type) {
  switch (Type) {
  case 0x1A:
    return "game data";
  case 0x1B:
    return "additional content";
  case 0x1C:
    return "additional license";
  case 0x1E:
    return "delta patch";
  default:
    return "";
  }
}

Error inspectPS4Package(StringRef File, Report &Out) {
  Expected<std::vector<PS4Entry>> Entries = ps4Entries(File);
  if (!Entries)
    return Entries.takeError();
  const auto *H = reinterpret_cast<const uint8_t *>(File.data());
  Out.Summary["format"] = "orbis-pkg";
  Out.Summary["profile"] = "ps4";
  Out.Summary["file_kind"] = "container";
  Out.Summary["content_id"] = fieldText(File, 0x40, 0x30);
  Out.tables({{"headers", "Headers"},
              {"entries", "Entries"},
              {"params", "PARAM.SFO"}});
  constexpr StringLiteral kBig = "big";
  if (Out.wants("headers")) {
    const uint32_t Flags = read32be(H + 4);
    Out.field("cnt.flags", "pkg_flags", Flags, H + 4, 4, kBig,
              Flags & 0x80000000u ? "Finalized package" : "Package flags");
    Out.field("cnt.entry_count", "entry_count", read32be(H + 0x10), H + 0x10, 4,
              kBig, "Entries");
    Out.field("cnt.entry_table_offset", "entry_table_offset",
              read32be(H + 0x18), H + 0x18, 4, kBig, "Entry table offset");
    Out.field("cnt.body_offset", "body_offset", read64be(H + 0x20), H + 0x20, 8,
              kBig, "Body offset");
    Out.field("cnt.body_size", "body_size", read64be(H + 0x28), H + 0x28, 8,
              kBig, "Body size");
    Field Content{"cnt.content_id", "content_id", fieldText(File, 0x40, 0x30),
                  "Content id"};
    Content.Encoding = Out.fileSpan(0x40, 0x30);
    Out.add(std::move(Content));
    const uint32_t Drm = read32be(H + 0x70);
    Out.field("cnt.drm_type", "drm_type", Drm, H + 0x70, 4, kBig,
              Drm == 0xF ? "PlayStation 4 DRM"
              : Drm == 0 ? "No DRM"
                         : "DRM type");
    const uint32_t Content2 = read32be(H + 0x74);
    const StringRef ContentName = ps4ContentType(Content2);
    Out.field("cnt.content_type", "content_type", Content2, H + 0x74, 4, kBig,
              ContentName.empty() ? "Content type" : ContentName);
    Out.field("cnt.content_flags", "content_flags", read32be(H + 0x78),
              H + 0x78, 4, kBig, "Content flags");
    Out.field("cnt.version_date", "version_date", read32be(H + 0x80), H + 0x80,
              4, kBig, "Version date");
    Out.field("cnt.pfs_image_count", "pfs_image_count", read32be(H + 0x404),
              H + 0x404, 4, kBig, "PFS images");
    Out.field("cnt.pfs_image_offset", "pfs_image_offset", read64be(H + 0x410),
              H + 0x410, 8, kBig, "PFS image offset (the title's files)");
    Out.field("cnt.pfs_image_size", "pfs_image_size", read64be(H + 0x418),
              H + 0x418, 8, kBig, "PFS image size");
    Out.field("cnt.package_size", "package_size", read64be(H + 0x430),
              H + 0x430, 8, kBig, "Package size");
  }
  if (Out.wants("entries")) {
    uint64_t Index = 0;
    for (const PS4Entry &E : *Entries) {
      Field Row{"cnt.entry." + std::to_string(Index), E.Name, hex(E.Size),
                "Entry " + hex(E.Id) +
                    (E.encrypted()
                         ? ", encrypted with key " +
                               std::to_string((E.Flags2 & 0xF000) >> 12)
                         : std::string(", stored in the clear"))};
      Row.Evidence = json::Object{{"index", Index++}, {"id", hex(E.Id)}};
      if (fits(File, E.Offset, E.Size)) {
        Row.Encoding = Out.fileSpan(E.Offset, E.Size);
        if (E.encrypted())
          Row.Evidence["extract_refused"] =
              "the entry is encrypted under keys this reader does not hold";
        else
          Row.Evidence["extract_member"] = Index - 1;
      } else {
        Row.Evidence["extract_refused"] = "the entry runs past the file";
      }
      Out.add(std::move(Row));
    }
  }
  if (Out.wants("params")) {
    const auto SFO =
        find_if(*Entries, [](const PS4Entry &E) { return E.Id == 0x1000; });
    if (SFO == Entries->end())
      Out.diagnostic("cnt.params_absent", "the package holds no PARAM.SFO");
    else if (SFO->encrypted())
      Out.diagnostic("cnt.params_encrypted",
                     "the package's PARAM.SFO is encrypted");
    else if (!fits(File, SFO->Offset, SFO->Size))
      Out.diagnostic("cnt.params_invalid",
                     "the package's PARAM.SFO runs past the file");
    else
      addSFOValues(File.substr(0, SFO->Offset + SFO->Size), SFO->Offset,
                   "cnt.param.", Out);
  }
  return Error::success();
}

} // namespace

bool isPlayStationPackage(StringRef File) {
  return startsWith(File, kSFOMagic) || startsWith(File, kPKGMagic) ||
         startsWith(File, kCNTMagic);
}

Error inspectPlayStationPackage(StringRef File, Report &Out) {
  if (startsWith(File, kPKGMagic))
    return inspectPS3Package(File, Out);
  if (startsWith(File, kCNTMagic))
    return inspectPS4Package(File, Out);
  Out.Summary["format"] = "param-sfo";
  Out.Summary["profile"] = "psf";
  Out.Summary["file_kind"] = "metadata";
  if (File.size() >= 8)
    Out.Summary["version"] = hex(read32le(File.data() + 4));
  Out.tables({{"params", "Parameters"}});
  if (Out.wants("params"))
    addSFOValues(File, 0, "sfo.", Out);
  return Error::success();
}

Expected<StringRef> extractPlayStationPackageFile(StringRef File,
                                                  const json::Value &Member,
                                                  std::vector<uint8_t> &Copy) {
  if (startsWith(File, kCNTMagic)) {
    Expected<std::vector<PS4Entry>> Entries = ps4Entries(File);
    if (!Entries)
      return Entries.takeError();
    const PS4Entry *Chosen = nullptr;
    if (const std::optional<int64_t> Index = Member.getAsInteger()) {
      if (*Index < 0 || uint64_t(*Index) >= Entries->size())
        return failed("The entries table lists no entry " + Twine(*Index));
      Chosen = &(*Entries)[*Index];
    } else if (const std::optional<StringRef> Name = Member.getAsString()) {
      const auto Found = find_if(*Entries, [&](const PS4Entry &E) {
        return StringRef(E.Name).equals_insensitive(*Name);
      });
      if (Found == Entries->end())
        return failed("The package holds no entry " + *Name);
      Chosen = &*Found;
    } else {
      return failed("Choose a package entry by its name or its index");
    }
    if (Chosen->encrypted())
      return failed(Chosen->Name + " is encrypted under keys this reader "
                                   "does not hold");
    if (!fits(File, Chosen->Offset, Chosen->Size))
      return failed(Chosen->Name + " runs past the file");
    return File.substr(Chosen->Offset, Chosen->Size);
  }
  if (!startsWith(File, kPKGMagic))
    return failed("A PARAM.SFO holds no files");
  Expected<PS3Package> P = ps3Package(File);
  if (!P)
    return P.takeError();
  if (!P->Debug)
    return failed("A retail package's files are encrypted under the "
                  "console's keys, which this reader does not hold");
  Expected<std::vector<PS3Entry>> Entries = ps3Entries(File, *P);
  if (!Entries)
    return Entries.takeError();
  const PS3Entry *Chosen = nullptr;
  if (const std::optional<int64_t> Index = Member.getAsInteger()) {
    if (*Index < 0 || uint64_t(*Index) >= Entries->size())
      return failed("The entries table lists no entry " + Twine(*Index));
    Chosen = &(*Entries)[*Index];
  } else if (const std::optional<StringRef> Name = Member.getAsString()) {
    const auto Found =
        find_if(*Entries, [&](const PS3Entry &E) { return E.Name == *Name; });
    if (Found == Entries->end())
      return failed("The package holds no entry " + *Name);
    Chosen = &*Found;
  } else {
    return failed("Choose a package entry by its name or its index");
  }
  if ((Chosen->Type & 0xFF) == 4 || (Chosen->Type & 0xFF) == 0x12)
    return failed(Chosen->Name + " is a directory");
  if (Chosen->Size > object::limits::kMaxPackageFileBytes)
    return failed(Chosen->Name + " is " + Twine(Chosen->Size) +
                  " bytes, more than " +
                  Twine(object::limits::kMaxPackageFileBytes));
  Expected<std::vector<uint8_t>> Data =
      debugData(File, *P, Chosen->Offset, Chosen->Size);
  if (!Data)
    return Data.takeError();
  Copy = std::move(*Data);
  return toStringRef(Copy);
}

} // namespace neverd::object
