//===- RPXModule.cpp - Wii U modules --------------------------------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// Read a Cafe OS module. Every number in it is big-endian.
//===----------------------------------------------------------------------===//

#include "neverd/loader/RPX/RPXModule.h"

#include "neverd/loader/Limits.h"

#include "llvm/ADT/STLExtras.h"
#include "llvm/ADT/StringExtras.h"
#include "llvm/ADT/StringRef.h"
#include "llvm/ADT/Twine.h"
#include "llvm/BinaryFormat/ELF.h"
#include "llvm/Support/CRC.h"
#include "llvm/Support/Endian.h"

#include <algorithm>
#include <cstring>
#include <optional>
#include <utility>
#include <zlib.h>

namespace neverd::rpx {
namespace {

using limits::loader::kMaxDeflateExpansion;
using limits::loader::kMaxRPXModuleBytes;

// The ELF header of a module, and its section, symbol and relocation records.
constexpr uint8_t kOSABI = 0xCA;
constexpr unsigned kHeaderBytes = 52;
constexpr unsigned kSectionBytes = 40;
constexpr unsigned kSymbolBytes = 16;
constexpr unsigned kRelocationBytes = 12;
constexpr unsigned kWordBytes = 4;
constexpr unsigned kTypeAt = 16;
constexpr unsigned kMachineAt = 18;
constexpr unsigned kVersionAt = 20;
constexpr unsigned kEntryAt = 24;
constexpr unsigned kSectionTableAt = 32;
constexpr unsigned kSectionEntryBytesAt = 46;
constexpr unsigned kSectionCountAt = 48;
constexpr unsigned kNameSectionAt = 50;

// The system's record of how to load the module, by offsets from its start.
constexpr uint16_t kInformationMagic = 0xCAFE;
constexpr unsigned kInformationBytes = 0x40;
constexpr unsigned kTextSizeAt = 0x04;
constexpr unsigned kDataSizeAt = 0x0C;
constexpr unsigned kSmallDataBaseAt = 0x24;
constexpr unsigned kSmallData2BaseAt = 0x28;
constexpr unsigned kStackSizeAt = 0x2C;
constexpr unsigned kInformationFlagsAt = 0x34;
constexpr unsigned kHeapSizeAt = 0x38;
constexpr uint32_t kProgramFlag = 2;
// Fields that later versions of the record add.
constexpr unsigned kMinimumSDKAt = 0x40;
constexpr unsigned kSDKVersionAt = 0x50;
constexpr unsigned kSDKRevisionAt = 0x54;
constexpr unsigned kTLSModuleIndexAt = 0x58;

// A section of exports is a count, a signature and that many pairs of an
// address and the offset of a name. One of imports starts with two such
// words, behind which its symbols have their places; the section's own name
// ends in the library's.
constexpr unsigned kExportHeaderBytes = 8;
constexpr unsigned kExportBytes = 8;
constexpr uint32_t kThreadLocalExport = 0x80000000;
constexpr unsigned kImportHeaderBytes = 8;
constexpr llvm::StringLiteral kFunctionImports = ".fimport_";
constexpr llvm::StringLiteral kVariableImports = ".dimport_";

llvm::Error failure(const llvm::Twine &Message) {
  return llvm::createStringError(llvm::inconvertibleErrorCode(),
                                 "Wii U module: " + Message);
}

std::string hex(uint64_t Value) {
  return "0x" + llvm::utohexstr(Value, /*LowerCase=*/false);
}

uint16_t half(llvm::ArrayRef<uint8_t> Bytes, size_t At) {
  return llvm::support::endian::read16be(Bytes.data() + At);
}

uint32_t word(llvm::ArrayRef<uint8_t> Bytes, size_t At) {
  return llvm::support::endian::read32be(Bytes.data() + At);
}

/// What reading a module may still take of memory. A file states sizes and
/// counts it need not have the bytes for, and its records can share one
/// section or one name: each is paid for before it is read.
class Allowance {
public:
  llvm::Error take(uint64_t Bytes, const llvm::Twine &What) {
    if (Bytes > Left)
      return failure(What + " would take it past the " +
                     hex(kMaxRPXModuleBytes) + " bytes a module may hold");
    Left -= Bytes;
    return llvm::Error::success();
  }

private:
  uint64_t Left = kMaxRPXModuleBytes;
};

/// The names in a section, each ended by a zero.
class Names {
public:
  Names() = default;
  /// What stands behind the last zero of \p Bytes is no name.
  explicit Names(llvm::ArrayRef<uint8_t> Bytes)
      : Text(llvm::toStringRef(Bytes)) {
    Text = Text.take_front(Text.rfind('\0') + 1);
  }

  /// The name from \p Offset on, or nothing where the section has none.
  std::optional<llvm::StringRef> at(uint32_t Offset) const {
    if (Offset >= Text.size())
      return std::nullopt;
    return Text.slice(Offset, Text.find('\0', Offset));
  }

private:
  llvm::StringRef Text;
};

/// The section records of a module, checked against the file. No section has
/// its bytes yet, and each is named by its place in the table.
struct SectionTable {
  std::vector<Section> Sections;
  /// Where the name of each is in section NameSection.
  std::vector<uint32_t> NameOffsets;
  uint32_t NameSection = 0;
};

llvm::Expected<SectionTable> readTable(llvm::ArrayRef<uint8_t> Bytes) {
  using namespace llvm::ELF;
  if (!hasRPXHeader(Bytes))
    return failure("the file does not start as one");
  if (Bytes[EI_VERSION] > EV_CURRENT || word(Bytes, kVersionAt) != EV_CURRENT)
    return failure("its header is of an unknown version");
  const uint32_t At = word(Bytes, kSectionTableAt);
  const uint32_t Count = half(Bytes, kSectionCountAt);
  const uint32_t EntryBytes = half(Bytes, kSectionEntryBytesAt);
  if (EntryBytes != 0 && EntryBytes != kSectionBytes)
    return failure("its section records do not have " +
                   llvm::Twine(kSectionBytes) + " bytes");
  // From SHN_LORESERVE on, a symbol's section index means no section.
  if (Count >= SHN_LORESERVE || At < kHeaderBytes || At > Bytes.size() ||
      (Bytes.size() - At) / kSectionBytes < Count)
    return failure("its " + llvm::Twine(Count) +
                   " section records are not in the file");
  const uint64_t End = At + uint64_t(Count) * kSectionBytes;

  SectionTable T;
  T.NameSection = half(Bytes, kNameSectionAt);
  T.Sections.resize(Count);
  T.NameOffsets.resize(Count);
  for (uint32_t I = 0; I < Count; ++I) {
    const auto Record =
        Bytes.slice(At + size_t(I) * kSectionBytes, kSectionBytes);
    T.NameOffsets[I] = word(Record, 0);
    Section &S = T.Sections[I];
    S.Name = "#" + std::to_string(I);
    S.Type = word(Record, 4);
    S.Flags = word(Record, 8);
    S.Address = word(Record, 12);
    S.FileOffset = word(Record, 16);
    S.FileSize = S.Size = word(Record, 20);
    S.Link = word(Record, 24);
    S.Info = word(Record, 28);
    S.EntryBytes = word(Record, 36);
    // The first record stands for no section; the tools leave others like it
    // where they drop a section.
    if (S.Type == SHT_NULL)
      S.Size = 0;
    else if (I == 0)
      return failure("its first section record is of a section");
    if (S.Type == SHT_NULL || S.Type == SHT_NOBITS) {
      S.FileSize = 0;
      continue;
    }
    if (!S.FileSize)
      continue;
    if (S.FileOffset > Bytes.size() || S.FileSize > Bytes.size() - S.FileOffset)
      return failure("section " + S.Name + " runs past the end of the file");
    if (S.FileOffset < kHeaderBytes ||
        (S.FileOffset >= At && S.FileOffset < End))
      return failure("section " + S.Name +
                     " starts among the file's own records");
  }
  if (T.NameSection == 0 || T.NameSection >= Count ||
      T.Sections[T.NameSection].Type != SHT_STRTAB)
    return failure("it has no section of section names");
  // The system finds these two by their place and reads them as they are.
  const Section &Sums = T.Sections[Count - 2], &Info = T.Sections[Count - 1];
  if (Sums.Type != Checksums || Sums.isCompressed())
    return failure("its last section but one is not that of its checksums");
  if (Info.Type != FileInformation || Info.isCompressed())
    return failure("its last section does not say how to load it");
  return T;
}

/// What the last section of the module in \p Bytes says.
llvm::Expected<Information> readInformation(const Section &S,
                                            llvm::ArrayRef<uint8_t> Bytes) {
  if (S.FileSize < kInformationBytes)
    return failure("what says how to load it is too short");
  const llvm::ArrayRef<uint8_t> Record = Bytes.slice(S.FileOffset, S.FileSize);
  if (half(Record, 0) != kInformationMagic)
    return failure("what says how to load it does not start as that does");
  const auto Later = [&](unsigned Field) {
    return Record.size() >= Field + sizeof(uint32_t) ? word(Record, Field) : 0;
  };
  Information Info;
  Info.TextSize = word(Record, kTextSizeAt);
  Info.DataSize = word(Record, kDataSizeAt);
  Info.SmallDataBase = word(Record, kSmallDataBaseAt);
  Info.SmallData2Base = word(Record, kSmallData2BaseAt);
  Info.StackSize = word(Record, kStackSizeAt);
  Info.HeapSize = word(Record, kHeapSizeAt);
  Info.IsProgram = (word(Record, kInformationFlagsAt) & kProgramFlag) != 0;
  Info.MinimumSDK = Later(kMinimumSDKAt);
  Info.SDKVersion = Later(kSDKVersionAt);
  Info.SDKRevision = Later(kSDKRevisionAt);
  Info.TLSModuleIndex = static_cast<uint16_t>(Later(kTLSModuleIndexAt) >> 16);
  return Info;
}

/// Take the bytes of \p S from the file, and expand them where they are
/// compressed.
llvm::Error readBytes(Section &S, llvm::ArrayRef<uint8_t> Bytes,
                      Allowance &Left) {
  if (!S.FileSize)
    return llvm::Error::success();
  const llvm::ArrayRef<uint8_t> Stored = Bytes.slice(S.FileOffset, S.FileSize);
  if (!S.isCompressed()) {
    if (llvm::Error E = Left.take(Stored.size(), "section " + S.Name))
      return E;
    S.Data.assign(Stored.begin(), Stored.end());
    return llvm::Error::success();
  }
  if (Stored.size() < sizeof(uint32_t))
    return failure("compressed section " + S.Name + " has no size");
  const auto Stream = Stored.drop_front(sizeof(uint32_t));
  S.Size = word(Stored, 0);
  // The system does not expand a section it takes for an empty one.
  if (!S.Size)
    return llvm::Error::success();
  const auto Misfit = [&] {
    return failure("section " + S.Name + " does not expand to its " +
                   hex(S.Size) + " bytes");
  };
  // No stream of this length can: nothing is made room for on its word.
  if (S.Size > uint64_t(Stream.size()) * kMaxDeflateExpansion)
    return Misfit();
  if (llvm::Error E = Left.take(S.Size, "section " + S.Name))
    return E;
  S.Data.resize(S.Size);
  uLongf Written = static_cast<uLongf>(S.Data.size());
  uLong Read = static_cast<uLong>(Stream.size());
  if (uncompress2(S.Data.data(), &Written, Stream.data(), &Read) != Z_OK ||
      Written != S.Data.size() || Read != Stream.size())
    return Misfit();
  return llvm::Error::success();
}

/// The bytes and the name of every section of \p T.
llvm::Error readSections(SectionTable &T, llvm::ArrayRef<uint8_t> Bytes,
                         Allowance &Left) {
  Section &OfNames = T.Sections[T.NameSection];
  if (llvm::Error E = readBytes(OfNames, Bytes, Left))
    return E;
  const Names Table(OfNames.Data);
  for (size_t I = 0; I < T.Sections.size(); ++I) {
    const std::optional<llvm::StringRef> Name = Table.at(T.NameOffsets[I]);
    if (!Name)
      return failure("section " + T.Sections[I].Name + " has no name");
    if (llvm::Error E = Left.take(Name->size(), "the names of its sections"))
      return E;
    if (!Name->empty())
      T.Sections[I].Name = Name->str();
  }
  for (Section &S : T.Sections)
    if (&S != &OfNames)
      if (llvm::Error E = readBytes(S, Bytes, Left))
        return E;
  return llvm::Error::success();
}

/// Mark the sections whose bytes are not those the module's checksums are of.
llvm::Error compareChecksums(std::vector<Section> &Sections) {
  const Section &Table = Sections[Sections.size() - 2];
  if (Table.Data.size() / sizeof(uint32_t) < Sections.size())
    return failure("its checksums are fewer than its sections");
  for (size_t I = 0; I < Sections.size(); ++I) {
    Section &S = Sections[I];
    // Its own checksum stays zero, as one of no bytes is.
    if (&S != &Table && !S.Data.empty())
      S.Intact = llvm::crc32(S.Data) == word(Table.Data, I * sizeof(uint32_t));
  }
  return llvm::Error::success();
}

/// The index of the module's table of symbols, or zero where it has none.
llvm::Expected<uint32_t> findSymbolTable(llvm::ArrayRef<Section> Sections) {
  uint32_t Found = 0;
  for (uint32_t I = 0; I < Sections.size(); ++I) {
    if (Sections[I].Type != llvm::ELF::SHT_SYMTAB)
      continue;
    if (Found)
      return failure("it has two tables of symbols, " + Sections[Found].Name +
                     " and " + Sections[I].Name);
    Found = I;
  }
  return Found;
}

llvm::Error readSymbols(Module &M, uint32_t Table, Allowance &Left) {
  if (!Table)
    return llvm::Error::success();
  const Section &Of = M.Sections[Table];
  const uint32_t EntryBytes = Of.EntryBytes ? Of.EntryBytes : kSymbolBytes;
  if (EntryBytes < kSymbolBytes || Of.Data.size() % EntryBytes)
    return failure("the symbols in section " + Of.Name +
                   " are not records of " + llvm::Twine(EntryBytes) + " bytes");
  Names Texts;
  if (Of.Link) {
    if (Of.Link >= M.Sections.size() ||
        M.Sections[Of.Link].Type != llvm::ELF::SHT_STRTAB)
      return failure("the symbols in section " + Of.Name +
                     " have no section of names");
    Texts = Names(M.Sections[Of.Link].Data);
  }
  const size_t Count = Of.Data.size() / EntryBytes;
  if (llvm::Error E = Left.take(uint64_t(Count) * sizeof(Symbol),
                                "the symbols in section " + Of.Name))
    return E;
  M.Symbols.resize(Count);
  size_t Nameless = 0, Nowhere = 0;
  for (size_t I = 0; I < Count; ++I) {
    const auto Record =
        llvm::ArrayRef<uint8_t>(Of.Data).slice(I * EntryBytes, kSymbolBytes);
    Symbol &S = M.Symbols[I];
    S.Address = word(Record, 4);
    S.Size = word(Record, 8);
    S.Kind = Record[12] & 0xF;
    S.Binding = Record[12] >> 4;
    S.Section = half(Record, 14);
    Nowhere +=
        S.Section >= M.Sections.size() && S.Section < llvm::ELF::SHN_LORESERVE;
    const uint32_t At = word(Record, 0);
    if (!At)
      continue;
    const std::optional<llvm::StringRef> Name = Texts.at(At);
    if (!Name) {
      ++Nameless;
      continue;
    }
    if (llvm::Error E = Left.take(Name->size(), "the names of its symbols"))
      return E;
    S.Name = Name->str();
  }
  if (Nameless)
    M.Remarks.push_back("symbols whose names are not in the module: " +
                        std::to_string(Nameless));
  if (Nowhere)
    M.Remarks.push_back("symbols in sections the module does not have: " +
                        std::to_string(Nowhere));
  return llvm::Error::success();
}

llvm::Error readImports(Module &M, Allowance &Left) {
  std::vector<llvm::StringRef> Libraries(M.Sections.size());
  for (size_t I = 0; I < M.Sections.size(); ++I) {
    const Section &S = M.Sections[I];
    if (S.Type != Imports)
      continue;
    Libraries[I] = S.Name;
    if ((!Libraries[I].consume_front(kFunctionImports) &&
         !Libraries[I].consume_front(kVariableImports)) ||
        Libraries[I].empty())
      return failure("the name of section " + S.Name +
                     " is not that of imports from a library");
  }
  for (uint32_t I = 0; I < M.Symbols.size(); ++I) {
    const Symbol &S = M.Symbols[I];
    if (S.Section >= M.Sections.size() || Libraries[S.Section].empty())
      continue;
    const Section &Of = M.Sections[S.Section];
    const bool ThreadLocal = S.Kind == llvm::ELF::STT_TLS;
    // One that lies before the section is far behind it by this distance.
    const uint32_t At = S.Address - Of.Address;
    if (At > Of.Size && !ThreadLocal)
      return failure("imported symbol " + llvm::Twine(I) +
                     (S.Name.empty() ? "" : ", " + S.Name + ",") +
                     " is outside section " + Of.Name);
    // The section itself has a symbol at its start, and the system looks for
    // none by a name that is none.
    if (At < kImportHeaderBytes || S.Name.empty())
      continue;
    if (llvm::Error E = Left.take(sizeof(ImportedSymbol) + S.Name.size() +
                                      Libraries[S.Section].size(),
                                  "what it imports"))
      return E;
    M.Imports.push_back({Libraries[S.Section].str(), S.Name, I, S.Address,
                         Of.isExecutable(), ThreadLocal});
  }
  return llvm::Error::success();
}

llvm::Error readExports(Module &M, Allowance &Left) {
  for (const Section &S : M.Sections) {
    if (S.Type != Exports)
      continue;
    const llvm::ArrayRef<uint8_t> Records = S.Data;
    const uint32_t Count =
        Records.size() < kExportHeaderBytes ? 0 : word(Records, 0);
    if (Records.size() < kExportHeaderBytes ||
        (Records.size() - kExportHeaderBytes) / kExportBytes < Count)
      return failure("the exports in section " + S.Name + " run past its end");
    const Names Texts(Records);
    for (uint32_t I = 0; I < Count; ++I) {
      const size_t At = kExportHeaderBytes + size_t(I) * kExportBytes;
      const uint32_t NameAt = word(Records, At + 4);
      const std::optional<llvm::StringRef> Name =
          Texts.at(NameAt & ~kThreadLocalExport);
      if (!Name || Name->empty())
        return failure("export " + llvm::Twine(I) + " of section " + S.Name +
                       " has no name");
      if (llvm::Error E = Left.take(sizeof(ExportedSymbol) + Name->size(),
                                    "what it exports"))
        return E;
      M.Exports.push_back(
          {Name->str(), word(Records, At),
           /*IsFunction=*/S.isExecutable(),
           /*IsThreadLocal=*/(NameAt & kThreadLocalExport) != 0});
    }
  }
  return llvm::Error::success();
}

llvm::Error readRelocations(Module &M, uint32_t SymbolTable, Allowance &Left) {
  for (const Section &S : M.Sections) {
    if (S.Type != llvm::ELF::SHT_RELA || S.Data.empty())
      continue;
    if (S.Info >= M.Sections.size())
      return failure("the relocations in section " + S.Name +
                     " are for no section");
    const Section &Of = M.Sections[S.Info];
    // The tools can drop a section and leave its relocations.
    if (Of.Type == llvm::ELF::SHT_NULL)
      continue;
    if (!SymbolTable || S.Link != SymbolTable)
      return failure("the relocations in section " + S.Name +
                     " are by no symbols of the module");
    if ((S.EntryBytes && S.EntryBytes != kRelocationBytes) ||
        S.Data.size() % kRelocationBytes)
      return failure("the relocations in section " + S.Name +
                     " are not records of " + llvm::Twine(kRelocationBytes) +
                     " bytes");
    const llvm::ArrayRef<uint8_t> Records = S.Data;
    if (llvm::Error E = Left.take(uint64_t(Records.size() / kRelocationBytes) *
                                      sizeof(Relocation),
                                  "the relocations in section " + S.Name))
      return E;
    for (size_t At = 0; At < Records.size(); At += kRelocationBytes) {
      const uint32_t Info = word(Records, At + 4);
      Relocation R;
      R.Address = word(Records, At);
      R.Section = static_cast<uint16_t>(S.Info);
      R.Type = static_cast<uint8_t>(Info);
      R.Symbol = Info >> 8;
      R.Addend = static_cast<int32_t>(word(Records, At + 8));
      if (R.Type == llvm::ELF::R_PPC_NONE)
        continue;
      if (R.Symbol >= M.Symbols.size())
        return failure("the relocation at " + hex(R.Address) +
                       " names no symbol of the module");
      if (R.Address < Of.Address || R.Address - Of.Address >= Of.Size)
        return failure("the relocation at " + hex(R.Address) +
                       " is outside section " + Of.Name);
      M.Relocations.push_back(R);
    }
  }
  return llvm::Error::success();
}

} // namespace

bool Section::isAllocated() const {
  return (Flags & llvm::ELF::SHF_ALLOC) != 0;
}

bool Section::isExecutable() const {
  return (Flags & llvm::ELF::SHF_EXECINSTR) != 0;
}

bool Section::isWritable() const { return (Flags & llvm::ELF::SHF_WRITE) != 0; }

bool Section::isThreadLocal() const {
  return (Flags & (kThreadLocalSection | llvm::ELF::SHF_TLS)) != 0;
}

bool Section::isCompressed() const {
  return Type != llvm::ELF::SHT_NOBITS && (Flags & kCompressedSection) != 0;
}

unsigned storedBytes(unsigned Type) {
  using namespace llvm::ELF;
  switch (Type) {
  case R_PPC_ADDR32:
  case R_PPC_REL24:
  case R_PPC_REL14:
  case R_PPC_DTPREL32:
  case EmbeddedSmallData21:
    return 4;
  case R_PPC_ADDR16_LO:
  case R_PPC_ADDR16_HI:
  case R_PPC_ADDR16_HA:
  case PCRelativeHighAdjusted:
  case PCRelativeHigh:
  case PCRelativeLow:
    return 2;
  default:
    return 0;
  }
}

std::vector<std::pair<uint64_t, uint64_t>>
relocatedFieldsInFile(const Module &M) {
  std::vector<std::pair<uint64_t, uint64_t>> Fields;
  for (const Relocation &R : M.Relocations) {
    const Section &Of = M.Sections[R.Section];
    const uint32_t At = R.Address - Of.Address;
    if (Of.isCompressed() || At >= Of.FileSize)
      continue;
    // What only the system knows is a word at most.
    const unsigned Known = storedBytes(R.Type);
    const uint32_t Bytes = Known ? Known : kWordBytes;
    Fields.emplace_back(uint64_t(Of.FileOffset) + At,
                        std::min(Bytes, Of.FileSize - At));
  }
  llvm::sort(Fields);
  return Fields;
}

bool hasRPXHeader(llvm::ArrayRef<uint8_t> Bytes) {
  using namespace llvm::ELF;
  if (Bytes.size() < kHeaderBytes ||
      std::memcmp(Bytes.data(), ElfMagic, std::strlen(ElfMagic)) != 0)
    return false;
  // Every tool writes 0xFE01 for programs and libraries alike, and the
  // system does not look at it.
  const uint16_t Type = half(Bytes, kTypeAt);
  return Bytes[EI_CLASS] == ELFCLASS32 && Bytes[EI_DATA] == ELFDATA2MSB &&
         Bytes[EI_OSABI] == kOSABI && Type >= ET_LOOS && Type <= ET_HIOS &&
         half(Bytes, kMachineAt) == EM_PPC;
}

llvm::Expected<Module> readRPX(llvm::ArrayRef<uint8_t> Bytes) {
  llvm::Expected<SectionTable> Table = readTable(Bytes);
  if (!Table)
    return Table.takeError();
  llvm::Expected<Information> Info =
      readInformation(Table->Sections.back(), Bytes);
  if (!Info)
    return Info.takeError();
  Allowance Left;
  if (llvm::Error E = readSections(*Table, Bytes, Left))
    return std::move(E);
  Module M;
  M.Entry = word(Bytes, kEntryAt);
  M.Info = *Info;
  M.Sections = std::move(Table->Sections);
  if (llvm::Error E = compareChecksums(M.Sections))
    return std::move(E);
  llvm::Expected<uint32_t> SymbolTable = findSymbolTable(M.Sections);
  if (!SymbolTable)
    return SymbolTable.takeError();
  if (llvm::Error E = readSymbols(M, *SymbolTable, Left))
    return std::move(E);
  if (llvm::Error E = readImports(M, Left))
    return std::move(E);
  if (llvm::Error E = readExports(M, Left))
    return std::move(E);
  if (llvm::Error E = readRelocations(M, *SymbolTable, Left))
    return std::move(E);
  return M;
}

llvm::Expected<Information> readRPXInformation(llvm::ArrayRef<uint8_t> Bytes) {
  llvm::Expected<SectionTable> Table = readTable(Bytes);
  if (!Table)
    return Table.takeError();
  return readInformation(Table->Sections.back(), Bytes);
}

} // namespace neverd::rpx
