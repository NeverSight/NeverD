//===- XBEModule.cpp - The structure of an original Xbox executable -------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// Read an XBE image's header, sections, certificate and kernel table. The
/// header's addresses are of the image as the system maps it: the headers
/// at the base address, from the start of the file, and each section at its
/// own address.
//===----------------------------------------------------------------------===//

#include "neverd/loader/XBE/XBEModule.h"

#include "neverd/loader/Limits.h"

#include "llvm/ADT/StringExtras.h"
#include "llvm/ADT/Twine.h"
#include "llvm/Support/ConvertUTF.h"
#include "llvm/Support/Endian.h"

#include <algorithm>
#include <optional>

namespace neverd::xbe {
namespace {

// "XBEH", as the first word of the file reads.
constexpr uint32_t kMagic = 0x48454258;
// The header's fields every image has, by their offsets from its start.
constexpr unsigned kFixedHeaderBytes = 0x178;
constexpr unsigned kBaseAt = 0x104;
constexpr unsigned kHeadersSizeAt = 0x108;
constexpr unsigned kImageSizeAt = 0x10C;
constexpr unsigned kImageHeaderSizeAt = 0x110;
constexpr unsigned kTimeDateStampAt = 0x114;
constexpr unsigned kCertificateAt = 0x118;
constexpr unsigned kSectionCountAt = 0x11C;
constexpr unsigned kSectionTableAt = 0x120;
constexpr unsigned kEntryAt = 0x128;
constexpr unsigned kTLSDirectoryAt = 0x12C;
constexpr unsigned kKernelTableAt = 0x158;
// A section header and its fields.
constexpr unsigned kSectionHeaderBytes = 0x38;
constexpr unsigned kSectionFlagsAt = 0x00;
constexpr unsigned kSectionVirtualAddressAt = 0x04;
constexpr unsigned kSectionVirtualSizeAt = 0x08;
constexpr unsigned kSectionRawAddressAt = 0x0C;
constexpr unsigned kSectionRawSizeAt = 0x10;
constexpr unsigned kSectionNameAt = 0x14;
// The certificate's fields up to the title's name, forty UTF-16 units.
constexpr unsigned kCertificateTitleIDAt = 0x08;
constexpr unsigned kCertificateTitleNameAt = 0x0C;
constexpr unsigned kTitleNameUnits = 40;
// A kernel table entry names a routine by ordinal; a zero ends the table.
constexpr uint32_t kOrdinalFlag = 0x80000000;

// The keys each kind of console keeps the entry and the kernel table's
// address XOR-ed with.
struct Keys {
  KeySet Set;
  uint32_t Entry;
  uint32_t KernelTable;
};
constexpr Keys kKeys[] = {
    {KeySet::Retail, 0xA8FC57AB, 0x5B6D40B6},
    {KeySet::Debug, 0x94859D4B, 0xEFB1F152},
    {KeySet::Chihiro, 0x40B5C16E, 0x2290059D},
    {KeySet::Beta, 0xE682F45B, 0x46437DCD},
};

llvm::Error failure(const llvm::Twine &Message) {
  return llvm::createStringError(llvm::inconvertibleErrorCode(),
                                 "XBE image: " + Message);
}

std::string hex(uint64_t Value) {
  return "0x" + llvm::utohexstr(Value, /*LowerCase=*/false);
}

uint32_t dword(llvm::ArrayRef<uint8_t> Bytes, uint64_t At) {
  return llvm::support::endian::read32le(Bytes.data() + At);
}

/// Whether \p Bytes hold \p Count bytes at \p At.
bool holds(llvm::ArrayRef<uint8_t> Bytes, uint64_t At, uint64_t Count) {
  return At <= Bytes.size() && Count <= Bytes.size() - At;
}

/// The file offset of \p Count bytes of the headers at address \p Address.
std::optional<uint64_t> headerOffset(const Module &M, uint32_t Address,
                                     uint64_t Count) {
  if (Address < M.Base)
    return std::nullopt;
  const uint64_t At = uint64_t(Address) - M.Base;
  if (At > M.HeadersSize || Count > M.HeadersSize - At)
    return std::nullopt;
  return At;
}

/// The file offset of the byte at \p Address of a section's file bytes, and
/// how many of them lie from there to the section's file end.
struct FileSpan {
  uint64_t At;
  uint64_t Left;
};
std::optional<FileSpan> sectionBytes(const Module &M, uint32_t Address) {
  for (const Section &S : M.Sections) {
    const uint32_t Held = std::min(S.RawSize, S.VirtualSize);
    if (Address >= S.VirtualAddress && Address - S.VirtualAddress < Held) {
      const uint32_t Into = Address - S.VirtualAddress;
      return FileSpan{uint64_t(S.RawAddress) + Into, uint64_t(Held) - Into};
    }
  }
  return std::nullopt;
}

/// Whether \p Entry is an address of a section's executable file bytes.
bool executableEntry(const Module &M, uint32_t Entry) {
  return llvm::any_of(M.Sections, [&](const Section &S) {
    return (S.Flags & section_flags::Executable) && Entry >= S.VirtualAddress &&
           Entry - S.VirtualAddress < std::min(S.RawSize, S.VirtualSize);
  });
}

/// The routines of the kernel table at \p Table, if the file holds a table
/// of ordinals there that a zero ends.
std::optional<std::vector<KernelImport>>
kernelImports(llvm::ArrayRef<uint8_t> Bytes, const Module &M, uint32_t Table) {
  const std::optional<FileSpan> Span = sectionBytes(M, Table);
  if (!Span)
    return std::nullopt;
  std::vector<KernelImport> Imports;
  for (uint64_t Into = 0;; Into += 4) {
    if (Into + 4 > Span->Left || !holds(Bytes, Span->At + Into, 4))
      return std::nullopt;
    const uint32_t Entry = dword(Bytes, Span->At + Into);
    if (Entry == 0)
      return Imports;
    const uint32_t Ordinal = Entry & ~kOrdinalFlag;
    if (!(Entry & kOrdinalFlag) || Ordinal > UINT16_MAX ||
        Imports.size() >= limits::loader::kMaxXBEKernelImports)
      return std::nullopt;
    Imports.push_back(KernelImport{static_cast<uint32_t>(Table + Into),
                                   static_cast<uint16_t>(Ordinal)});
  }
}

llvm::Error readSections(llvm::ArrayRef<uint8_t> Bytes, Module &M) {
  const uint32_t Count = dword(Bytes, kSectionCountAt);
  if (Count > limits::loader::kMaxXBESections)
    return failure("the header lists " + llvm::Twine(Count) +
                   " sections, more than " +
                   llvm::Twine(limits::loader::kMaxXBESections));
  const uint32_t TableAddress = dword(Bytes, kSectionTableAt);
  const std::optional<uint64_t> Table =
      headerOffset(M, TableAddress, uint64_t(Count) * kSectionHeaderBytes);
  if (!Table)
    return failure("the section table at " + hex(TableAddress) +
                   " lies outside the headers");
  for (uint32_t I = 0; I < Count; ++I) {
    const uint64_t At = *Table + uint64_t(I) * kSectionHeaderBytes;
    Section S;
    S.Flags = dword(Bytes, At + kSectionFlagsAt);
    S.VirtualAddress = dword(Bytes, At + kSectionVirtualAddressAt);
    S.VirtualSize = dword(Bytes, At + kSectionVirtualSizeAt);
    S.RawAddress = dword(Bytes, At + kSectionRawAddressAt);
    S.RawSize = dword(Bytes, At + kSectionRawSizeAt);
    const uint32_t NameAddress = dword(Bytes, At + kSectionNameAt);
    const std::string Which = "section " + std::to_string(I);
    if (uint64_t(S.VirtualAddress) + S.VirtualSize > UINT32_MAX + uint64_t(1))
      return failure(Which + " ends past the address space");
    if (!holds(Bytes, S.RawAddress, S.RawSize))
      return failure(Which + "'s " + hex(S.RawSize) + " bytes at " +
                     hex(S.RawAddress) + " lie past the end of the file");
    // The name: bytes of the headers up to a zero.
    const std::optional<uint64_t> Name = headerOffset(M, NameAddress, 1);
    if (!Name)
      return failure(Which + "'s name at " + hex(NameAddress) +
                     " lies outside the headers");
    uint64_t End = *Name;
    while (End < M.HeadersSize && Bytes[End] != 0 &&
           End - *Name < limits::loader::kMaxXBESectionNameBytes)
      ++End;
    if (End == M.HeadersSize || Bytes[End] != 0)
      return failure(Which + "'s name at " + hex(NameAddress) +
                     " does not end within the headers");
    S.Name.assign(reinterpret_cast<const char *>(Bytes.data() + *Name),
                  End - *Name);
    M.Sections.push_back(std::move(S));
  }
  // The system maps the headers and each section where it says; none of
  // them may lie over another.
  std::vector<std::pair<uint64_t, uint64_t>> Extents;
  Extents.emplace_back(M.Base, uint64_t(M.Base) + M.HeadersSize);
  for (const Section &S : M.Sections)
    if (S.VirtualSize)
      Extents.emplace_back(S.VirtualAddress,
                           uint64_t(S.VirtualAddress) + S.VirtualSize);
  std::sort(Extents.begin(), Extents.end());
  for (size_t I = 1; I < Extents.size(); ++I)
    if (Extents[I].first < Extents[I - 1].second)
      return failure("the bytes mapped at " + hex(Extents[I].first) +
                     " lie over those mapped before them");
  return llvm::Error::success();
}

llvm::Error readCertificate(llvm::ArrayRef<uint8_t> Bytes, Module &M) {
  const uint32_t Address = dword(Bytes, kCertificateAt);
  const std::optional<uint64_t> At =
      headerOffset(M, Address, kCertificateTitleNameAt + 2 * kTitleNameUnits);
  if (!At)
    return failure("the certificate at " + hex(Address) +
                   " lies outside the headers");
  M.TitleID = dword(Bytes, *At + kCertificateTitleIDAt);
  llvm::SmallVector<llvm::UTF16, kTitleNameUnits> Units;
  for (unsigned I = 0; I < kTitleNameUnits; ++I) {
    const uint16_t Unit = llvm::support::endian::read16le(
        Bytes.data() + *At + kCertificateTitleNameAt + 2 * I);
    if (Unit == 0)
      break;
    Units.push_back(Unit);
  }
  if (!llvm::convertUTF16ToUTF8String(Units, M.TitleName))
    return failure("the certificate's title name is not UTF-16");
  return llvm::Error::success();
}

} // namespace

llvm::StringRef keySetName(KeySet Keys) {
  switch (Keys) {
  case KeySet::Retail:
    return "retail";
  case KeySet::Debug:
    return "debug";
  case KeySet::Chihiro:
    return "Chihiro";
  case KeySet::Beta:
    return "beta";
  }
  return "unknown";
}

bool hasXBEHeader(llvm::ArrayRef<uint8_t> Bytes) {
  return holds(Bytes, 0, 4) && dword(Bytes, 0) == kMagic;
}

llvm::Expected<Module> readXBE(llvm::ArrayRef<uint8_t> Bytes) {
  if (!hasXBEHeader(Bytes))
    return failure("the file does not start with XBEH");
  if (!holds(Bytes, 0, kFixedHeaderBytes))
    return failure("the file holds " + llvm::Twine(Bytes.size()) +
                   " bytes, fewer than a header's " +
                   llvm::Twine(kFixedHeaderBytes));
  Module M;
  M.Base = dword(Bytes, kBaseAt);
  M.HeadersSize = dword(Bytes, kHeadersSizeAt);
  M.ImageSize = dword(Bytes, kImageSizeAt);
  M.TimeDateStamp = dword(Bytes, kTimeDateStampAt);
  M.TLSDirectory = dword(Bytes, kTLSDirectoryAt);
  const uint32_t ImageHeaderSize = dword(Bytes, kImageHeaderSizeAt);
  if (M.HeadersSize < kFixedHeaderBytes || !holds(Bytes, 0, M.HeadersSize) ||
      uint64_t(M.Base) + M.HeadersSize > UINT32_MAX + uint64_t(1))
    return failure("the headers' " + hex(M.HeadersSize) +
                   " bytes do not fit the file or the address space");
  if (ImageHeaderSize < kFixedHeaderBytes || ImageHeaderSize > M.HeadersSize)
    return failure("the image header's size " + hex(ImageHeaderSize) +
                   " is not that of a header within the headers");
  if (llvm::Error E = readSections(Bytes, M))
    return std::move(E);
  if (llvm::Error E = readCertificate(Bytes, M))
    return std::move(E);
  // The key: the one under which the entry is executable code and the
  // kernel table a table of ordinals that ends.
  const uint32_t KeptEntry = dword(Bytes, kEntryAt);
  const uint32_t KeptTable = dword(Bytes, kKernelTableAt);
  std::optional<Keys> Found;
  std::vector<KernelImport> Imports;
  for (const Keys &K : kKeys) {
    const uint32_t Entry = KeptEntry ^ K.Entry;
    const uint32_t Table = KeptTable ^ K.KernelTable;
    if (!executableEntry(M, Entry))
      continue;
    std::optional<std::vector<KernelImport>> Named =
        kernelImports(Bytes, M, Table);
    if (!Named)
      continue;
    if (Found)
      return failure("the entry and the kernel table read under both the " +
                     keySetName(Found->Set) + " and the " + keySetName(K.Set) +
                     " keys");
    Found = K;
    Imports = std::move(*Named);
  }
  if (!Found)
    return failure("under no key of a retail, debug, Chihiro or beta console "
                   "is the entry executable code and the kernel table a "
                   "table of ordinals");
  M.Keys = Found->Set;
  M.Entry = KeptEntry ^ Found->Entry;
  M.KernelTable = KeptTable ^ Found->KernelTable;
  M.KernelImports = std::move(Imports);
  return M;
}

} // namespace neverd::xbe
