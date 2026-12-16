//===- CILMetadata.cpp - The metadata of a CLI assembly -------------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// The CLI header, metadata root, streams, tables, heaps and method bodies of
/// ECMA-335 partition II, each read within its bounds.
//===----------------------------------------------------------------------===//

#include "neverd/loader/CIL/CILMetadata.h"

#include "neverd/loader/Limits.h"

#include "llvm/ADT/StringExtras.h"
#include "llvm/ADT/Twine.h"
#include "llvm/BinaryFormat/COFF.h"
#include "llvm/Object/COFF.h"
#include "llvm/Support/ConvertUTF.h"
#include "llvm/Support/Endian.h"
#include "llvm/Support/MemoryBuffer.h"

#include <algorithm>
#include <cassert>

namespace neverd::cil {
namespace {

llvm::Error fail(uint64_t Offset, const llvm::Twine &Why) {
  return llvm::createStringError(llvm::inconvertibleErrorCode(),
                                 "CLI assembly: at 0x" +
                                     llvm::utohexstr(Offset) + ": " + Why);
}

uint16_t le16(llvm::ArrayRef<uint8_t> B, size_t At) {
  return llvm::support::endian::read16le(B.data() + At);
}
uint32_t le32(llvm::ArrayRef<uint8_t> B, size_t At) {
  return llvm::support::endian::read32le(B.data() + At);
}
uint64_t le64(llvm::ArrayRef<uint8_t> B, size_t At) {
  return llvm::support::endian::read64le(B.data() + At);
}

/// A column's kind: its width depends on the heap sizes or row counts.
enum class ColumnKind : uint8_t {
  Fixed2,
  Fixed4,
  String,
  Guid,
  Blob,
  Index,
  Coded
};
struct ColumnSpec {
  ColumnKind Kind;
  uint8_t Target; // the table of an Index, the kind of a Coded
};

#define CIL_FIXED2 ColumnSpec{ColumnKind::Fixed2, 0}
#define CIL_FIXED4 ColumnSpec{ColumnKind::Fixed4, 0}
#define CIL_STRING ColumnSpec{ColumnKind::String, 0}
#define CIL_GUID ColumnSpec{ColumnKind::Guid, 0}
#define CIL_BLOB ColumnSpec{ColumnKind::Blob, 0}
#define CIL_INDEX(T)                                                           \
  ColumnSpec { ColumnKind::Index, uint8_t(Table::T) }
#define CIL_CODED(C)                                                           \
  ColumnSpec { ColumnKind::Coded, uint8_t(CodedIndex::C) }

struct TableSpec {
  bool Defined = false;
  const char *Name = "";
  std::vector<ColumnSpec> Columns;
};

const std::array<TableSpec, kTableCount> &tableSpecs() {
  static const std::array<TableSpec, kTableCount> Specs = [] {
    std::array<TableSpec, kTableCount> S{};
#define NEVERD_CIL_TABLE(Number, Name, ...)                                    \
  S[Number] = TableSpec{true, #Name, {__VA_ARGS__}};
#include "neverd/loader/CIL/CILTables.def"
    return S;
  }();
  return Specs;
}

#undef CIL_FIXED2
#undef CIL_FIXED4
#undef CIL_STRING
#undef CIL_GUID
#undef CIL_BLOB
#undef CIL_INDEX
#undef CIL_CODED

/// No table: a coded index's tag that selects none.
constexpr uint8_t kNoTable = 0xFF;

struct CodedSpec {
  unsigned Bits;
  std::vector<uint8_t> Tables;
};

const std::vector<CodedSpec> &codedSpecs() {
  static const std::vector<CodedSpec> Specs = [] {
  // Each table's number by its name, as the coded indices list them.
#define NEVERD_CIL_TABLE(Number, Name, ...)                                    \
  [[maybe_unused]] constexpr uint8_t Name = Number;
#include "neverd/loader/CIL/CILTables.def"
    [[maybe_unused]] constexpr uint8_t None = kNoTable;
    std::vector<CodedSpec> S;
#define NEVERD_CIL_CODED_INDEX(Name, Bits, ...)                                \
  S.push_back(CodedSpec{Bits, {__VA_ARGS__}});
#include "neverd/loader/CIL/CILTables.def"
    return S;
  }();
  return Specs;
}

} // namespace

llvm::StringRef tableName(Table T) {
  const auto &Spec = tableSpecs()[size_t(T)];
  return Spec.Defined ? Spec.Name : "?";
}

llvm::Expected<uint64_t> Metadata::fileOffset(uint32_t RVA,
                                              uint32_t Bytes) const {
  for (const Section &S : Sections)
    if (RVA >= S.VirtualAddress && uint64_t(RVA) - S.VirtualAddress <
                                       std::max(S.VirtualSize, S.FileSize)) {
      const uint64_t Into = RVA - S.VirtualAddress;
      if (Into + Bytes > S.FileSize ||
          uint64_t(S.FileOffset) + Into + Bytes > File.size())
        return fail(S.FileOffset + Into, "RVA 0x" + llvm::utohexstr(RVA) +
                                             " runs past its section's "
                                             "bytes in the file");
      return S.FileOffset + Into;
    }
  return fail(0, "RVA 0x" + llvm::utohexstr(RVA) + " lies in no section");
}

uint32_t Metadata::cell(Table T, uint32_t Row, unsigned Column) const {
  const size_t I = size_t(T);
  assert(Row >= 1 && Row <= Rows[I] && Column < Columns[I].size() &&
         "a cell of a row and column the table has");
  const auto [Offset, Width] = Columns[I][Column];
  const size_t At = TableStart[I] + size_t(Row - 1) * RowSize[I] + Offset;
  return Width == 2 ? le16(Tables, At) : le32(Tables, At);
}

llvm::Expected<RowRef> Metadata::decode(CodedIndex Kind, uint32_t Value) const {
  const CodedSpec &Spec = codedSpecs()[size_t(Kind)];
  const uint32_t Tag = Value & ((1u << Spec.Bits) - 1);
  const uint32_t Row = Value >> Spec.Bits;
  if (Tag >= Spec.Tables.size() || Spec.Tables[Tag] == kNoTable)
    return fail(TablesOffset, "coded index 0x" + llvm::utohexstr(Value) +
                                  " has tag " + llvm::Twine(Tag) +
                                  ", which names no table");
  return index(Table(Spec.Tables[Tag]), Row);
}

llvm::Expected<RowRef> Metadata::index(Table T, uint32_t Value) const {
  if (Value > Rows[size_t(T)])
    return fail(TablesOffset, "row " + llvm::Twine(Value) + " of " +
                                  tableName(T) + ", which has " +
                                  llvm::Twine(Rows[size_t(T)]));
  return RowRef{T, Value};
}

std::pair<uint32_t, uint32_t> Metadata::ownedRange(Table T, uint32_t Row,
                                                   unsigned Column) const {
  const ColumnSpec Spec = tableSpecs()[size_t(T)].Columns[Column];
  assert(Spec.Kind == ColumnKind::Index && "a list column");
  const uint32_t Last = Rows[Spec.Target] + 1;
  const uint32_t Begin = std::min(cell(T, Row, Column), Last);
  const uint32_t End =
      Row < Rows[size_t(T)] ? std::min(cell(T, Row + 1, Column), Last) : Last;
  return {Begin, std::max(Begin, End)};
}

llvm::Expected<llvm::StringRef> Metadata::string(uint32_t Index) const {
  if (Index >= Strings.size())
    return fail(StringsOffset, "string " + llvm::Twine(Index) +
                                   " past the string heap's " +
                                   llvm::Twine(Strings.size()) + " bytes");
  const auto Rest = Strings.drop_front(Index);
  const auto End = std::find(Rest.begin(), Rest.end(), 0);
  if (End == Rest.end())
    return fail(StringsOffset + Index, "a string runs past its heap");
  return llvm::StringRef(reinterpret_cast<const char *>(Rest.data()),
                         size_t(End - Rest.begin()));
}

namespace {
/// A blob's or user string's length prefix (II.24.2.4) at \p At of \p Heap:
/// the length and the bytes the prefix took.
llvm::Expected<std::pair<uint32_t, unsigned>>
lengthPrefix(llvm::ArrayRef<uint8_t> Heap, uint64_t HeapOffset, uint32_t At) {
  if (At >= Heap.size())
    return fail(HeapOffset, "index " + llvm::Twine(At) + " past the heap's " +
                                llvm::Twine(Heap.size()) + " bytes");
  const uint8_t First = Heap[At];
  if (!(First & 0x80))
    return std::make_pair(uint32_t(First), 1u);
  if ((First & 0xC0) == 0x80) {
    if (At + 2 > Heap.size())
      return fail(HeapOffset + At, "a length prefix runs past its heap");
    return std::make_pair(uint32_t(First & 0x3F) << 8 | Heap[At + 1], 2u);
  }
  if ((First & 0xE0) == 0xC0) {
    if (At + 4 > Heap.size())
      return fail(HeapOffset + At, "a length prefix runs past its heap");
    return std::make_pair(uint32_t(First & 0x1F) << 24 |
                              uint32_t(Heap[At + 1]) << 16 |
                              uint32_t(Heap[At + 2]) << 8 | Heap[At + 3],
                          4u);
  }
  return fail(HeapOffset + At, "length prefix 0x" + llvm::utohexstr(First) +
                                   " is not one ECMA-335 encodes");
}
} // namespace

llvm::Expected<llvm::ArrayRef<uint8_t>> Metadata::blob(uint32_t Index) const {
  auto Prefix = lengthPrefix(Blobs, BlobsOffset, Index);
  if (!Prefix)
    return Prefix.takeError();
  const uint64_t Start = uint64_t(Index) + Prefix->second;
  if (Start + Prefix->first > Blobs.size())
    return fail(BlobsOffset + Index, "a blob of " + llvm::Twine(Prefix->first) +
                                         " bytes runs past its heap");
  return Blobs.slice(Start, Prefix->first);
}

llvm::Expected<std::string> Metadata::userString(uint32_t Index) const {
  auto Units = userStringUnits(Index);
  if (!Units)
    return Units.takeError();
  const std::vector<llvm::UTF16> Text16(Units->begin(), Units->end());
  std::string Text;
  if (!Text16.empty() && !llvm::convertUTF16ToUTF8String(Text16, Text))
    return fail(UserStringsOffset + Index, "a user string is not UTF-16");
  return Text;
}

llvm::Expected<std::vector<uint16_t>>
Metadata::userStringUnits(uint32_t Index) const {
  auto Prefix = lengthPrefix(UserStrings, UserStringsOffset, Index);
  if (!Prefix)
    return Prefix.takeError();
  const uint64_t Start = uint64_t(Index) + Prefix->second;
  if (Start + Prefix->first > UserStrings.size())
    return fail(UserStringsOffset + Index, "a user string runs past its heap");
  // UTF-16 code units, then one byte that flags characters outside ASCII.
  const auto Bytes = UserStrings.slice(Start, Prefix->first);
  if (Bytes.size() % 2 != 1 && !Bytes.empty())
    return fail(UserStringsOffset + Index, "a user string of " +
                                               llvm::Twine(Bytes.size()) +
                                               " bytes has no final flag byte");
  std::vector<uint16_t> Units;
  for (size_t K = 0; K + 1 < Bytes.size(); K += 2)
    Units.push_back(uint16_t(Bytes[K] | Bytes[K + 1] << 8));
  return Units;
}

llvm::Expected<llvm::ArrayRef<uint8_t>>
Metadata::rvaBytes(uint32_t RVA, uint32_t Bytes) const {
  auto At = fileOffset(RVA, Bytes);
  if (!At)
    return At.takeError();
  return File.slice(*At, Bytes);
}

llvm::Expected<MethodBody> Metadata::methodBody(uint32_t RVA) const {
  auto At = fileOffset(RVA, 1);
  if (!At)
    return At.takeError();
  const uint64_t Start = *At;
  MethodBody Body;
  const uint8_t First = File[Start];
  uint64_t CodeStart = 0, CodeSize = 0;
  bool MoreSections = false;
  if ((First & 3) == 2) { // tiny
    Body.MaxStack = 8;
    CodeStart = Start + 1;
    CodeSize = First >> 2;
  } else if ((First & 3) == 3) { // fat
    if (Start + 12 > File.size())
      return fail(Start, "a fat method header runs past the file");
    const uint16_t FlagsAndSize = le16(File, Start);
    const unsigned HeaderWords = FlagsAndSize >> 12;
    if (HeaderWords < 3)
      return fail(Start, "a fat method header of " + llvm::Twine(HeaderWords) +
                             " words");
    MoreSections = FlagsAndSize & 0x8;
    Body.InitLocals = FlagsAndSize & 0x10;
    Body.MaxStack = le16(File, Start + 2);
    CodeSize = le32(File, Start + 4);
    Body.LocalsToken = le32(File, Start + 8);
    CodeStart = Start + 4 * HeaderWords;
  } else {
    return fail(Start, "method header 0x" + llvm::utohexstr(First) +
                           " is neither tiny nor fat");
  }
  if (CodeStart + CodeSize > File.size())
    return fail(Start, "a method's " + llvm::Twine(CodeSize) +
                           " bytes of code run past the file");
  Body.CodeOffset = CodeStart;
  Body.Code = File.slice(CodeStart, CodeSize);
  uint64_t Next = CodeStart + CodeSize;
  for (unsigned Count = 0; MoreSections; ++Count) {
    if (Count >= limits::loader::kMaxCILMethodDataSections)
      return fail(Next,
                  "a method has more than " +
                      llvm::Twine(limits::loader::kMaxCILMethodDataSections) +
                      " data sections");
    Next = (Next + 3) & ~uint64_t(3);
    if (Next + 4 > File.size())
      return fail(Next, "a method data section runs past the file");
    const uint8_t Kind = File[Next];
    const bool Fat = Kind & 0x40;
    MoreSections = Kind & 0x80;
    const uint32_t Size = Fat ? (le32(File, Next) >> 8) : File[Next + 1];
    if (Size < 4 || Next + Size > File.size())
      return fail(Next,
                  "a method data section of " + llvm::Twine(Size) + " bytes");
    if (!(Kind & 0x1)) {
      // Only exception tables are defined; another kind is skipped whole.
      Next += Size;
      continue;
    }
    const unsigned ClauseBytes = Fat ? 24 : 12;
    if ((Size - 4) % ClauseBytes)
      return fail(Next, "an exception table of " + llvm::Twine(Size) +
                            " bytes is not whole clauses");
    for (uint64_t C = Next + 4; C < Next + Size; C += ClauseBytes) {
      ExceptionClause Clause;
      if (Fat) {
        Clause.Flags = ExceptionClause::Kind(le32(File, C) & 7);
        Clause.TryOffset = le32(File, C + 4);
        Clause.TryLength = le32(File, C + 8);
        Clause.HandlerOffset = le32(File, C + 12);
        Clause.HandlerLength = le32(File, C + 16);
        Clause.ClassTokenOrFilterOffset = le32(File, C + 20);
      } else {
        Clause.Flags = ExceptionClause::Kind(le16(File, C) & 7);
        Clause.TryOffset = le16(File, C + 2);
        Clause.TryLength = File[C + 4];
        Clause.HandlerOffset = le16(File, C + 5);
        Clause.HandlerLength = File[C + 7];
        Clause.ClassTokenOrFilterOffset = le32(File, C + 8);
      }
      const auto Kind = uint32_t(Clause.Flags);
      if (Kind != 0 && Kind != 1 && Kind != 2 && Kind != 4)
        return fail(C, "exception clause kind " + llvm::Twine(Kind) +
                           " is not one ECMA-335 defines");
      if (uint64_t(Clause.TryOffset) + Clause.TryLength > CodeSize ||
          uint64_t(Clause.HandlerOffset) + Clause.HandlerLength > CodeSize)
        return fail(C, "an exception clause covers code past the method's");
      Body.Clauses.push_back(Clause);
    }
    Next += Size;
  }
  return std::move(Body);
}

bool isCLIAssembly(llvm::ArrayRef<uint8_t> File) {
  auto Object = llvm::object::COFFObjectFile::create(
      llvm::MemoryBufferRef(llvm::toStringRef(File), "assembly"));
  if (!Object) {
    llvm::consumeError(Object.takeError());
    return false;
  }
  const auto *Directory =
      (*Object)->getDataDirectory(llvm::COFF::CLR_RUNTIME_HEADER);
  return Directory && Directory->RelativeVirtualAddress && Directory->Size;
}

llvm::Expected<Metadata> readMetadata(llvm::ArrayRef<uint8_t> File) {
  if (File.size() > limits::loader::kMaxCILAssemblyBytes)
    return fail(0, "the file is larger than the " +
                       llvm::Twine(limits::loader::kMaxCILAssemblyBytes) +
                       " bytes read");
  auto Object = llvm::object::COFFObjectFile::create(
      llvm::MemoryBufferRef(llvm::toStringRef(File), "assembly"));
  if (!Object)
    return fail(0, "not a PE image: " + llvm::toString(Object.takeError()));
  Metadata M;
  M.File = File;
  for (const auto &S : (*Object)->sections()) {
    const llvm::object::coff_section *C = (*Object)->getCOFFSection(S);
    M.Sections.push_back({C->VirtualAddress, C->VirtualSize,
                          C->PointerToRawData, C->SizeOfRawData});
  }
  const auto *Directory =
      (*Object)->getDataDirectory(llvm::COFF::CLR_RUNTIME_HEADER);
  if (!Directory || !Directory->RelativeVirtualAddress)
    return fail(0, "the PE image has no CLI header (data directory 14)");
  // The CLI header (II.25.3.3).
  auto Header = M.fileOffset(Directory->RelativeVirtualAddress, 72);
  if (!Header)
    return Header.takeError();
  if (le32(File, *Header) < 72)
    return fail(*Header, "the CLI header's size is " +
                             llvm::Twine(le32(File, *Header)) + " bytes");
  const uint32_t MetadataRVA = le32(File, *Header + 8);
  const uint32_t MetadataSize = le32(File, *Header + 12);
  M.Flags = le32(File, *Header + 16);
  M.EntryPointToken = le32(File, *Header + 20);
  auto Root = M.fileOffset(MetadataRVA, MetadataSize);
  if (!Root)
    return Root.takeError();
  const auto MD = File.slice(*Root, MetadataSize);
  // The metadata root (II.24.2.1).
  if (MD.size() < 20 || le32(MD, 0) != 0x424A5342)
    return fail(*Root, "no BSJB metadata signature");
  const uint32_t VersionBytes = le32(MD, 12);
  if (VersionBytes > limits::loader::kMaxCILVersionBytes ||
      16 + uint64_t(VersionBytes) + 4 > MD.size())
    return fail(*Root + 12,
                "a version string of " + llvm::Twine(VersionBytes) + " bytes");
  M.Version = llvm::StringRef(reinterpret_cast<const char *>(MD.data() + 16),
                              VersionBytes)
                  .split('\0')
                  .first.str();
  size_t At = 16 + VersionBytes;
  const uint16_t StreamCount = le16(MD, At + 2);
  if (StreamCount > limits::loader::kMaxCILStreams)
    return fail(*Root + At, llvm::Twine(StreamCount) + " streams");
  At += 4;
  bool SawTables = false;
  for (unsigned S = 0; S < StreamCount; ++S) {
    if (At + 8 > MD.size())
      return fail(*Root + At, "a stream header runs past the metadata");
    const uint32_t Offset = le32(MD, At), Size = le32(MD, At + 4);
    At += 8;
    const size_t NameStart = At;
    while (At < MD.size() && MD[At] && At - NameStart < 32)
      ++At;
    if (At >= MD.size() || MD[At])
      return fail(*Root + NameStart, "a stream name is not terminated");
    const llvm::StringRef Name(
        reinterpret_cast<const char *>(MD.data()) + NameStart, At - NameStart);
    At = (At + 4) & ~size_t(3);
    if (uint64_t(Offset) + Size > MD.size())
      return fail(*Root + NameStart,
                  "stream " + Name + " lies past the metadata");
    const auto Bytes = MD.slice(Offset, Size);
    const uint64_t Where = *Root + Offset;
    if (Name == "#~" || Name == "#-") {
      M.Tables = Bytes;
      M.TablesOffset = Where;
      SawTables = true;
    } else if (Name == "#Strings") {
      M.Strings = Bytes;
      M.StringsOffset = Where;
    } else if (Name == "#US") {
      M.UserStrings = Bytes;
      M.UserStringsOffset = Where;
    } else if (Name == "#GUID") {
      M.Guids = Bytes;
    } else if (Name == "#Blob") {
      M.Blobs = Bytes;
      M.BlobsOffset = Where;
    }
  }
  if (!SawTables)
    return fail(*Root, "the metadata has no table stream");
  // The table stream (II.24.2.6).
  const auto T = M.Tables;
  if (T.size() < 24)
    return fail(M.TablesOffset, "the table stream is shorter than its header");
  const uint8_t HeapSizes = T[6];
  const uint64_t Valid = le64(T, 8);
  size_t Row = 24;
  for (unsigned I = 0; I < 64; ++I) {
    if (!(Valid >> I & 1))
      continue;
    if (I >= kTableCount || !tableSpecs()[I].Defined)
      return fail(M.TablesOffset + 8, "table 0x" + llvm::utohexstr(I) +
                                          " is not one ECMA-335 defines");
    if (Row + 4 > T.size())
      return fail(M.TablesOffset + Row, "row counts run past the stream");
    M.Rows[I] = le32(T, Row);
    if (M.Rows[I] > limits::loader::kMaxCILTableRows)
      return fail(M.TablesOffset + Row,
                  tableName(Table(I)) + " has " + llvm::Twine(M.Rows[I]) +
                      " rows, more than a token can name");
    Row += 4;
  }
  // Some writers add four bytes of extra data after the row counts.
  if (HeapSizes & 0x40)
    Row += 4;
  const unsigned StringWidth = HeapSizes & 1 ? 4 : 2,
                 GuidWidth = HeapSizes & 2 ? 4 : 2,
                 BlobWidth = HeapSizes & 4 ? 4 : 2;
  const auto IndexWidth = [&](uint8_t Target) -> unsigned {
    return M.Rows[Target] > 0xFFFF ? 4 : 2;
  };
  const auto CodedWidth = [&](uint8_t Kind) -> unsigned {
    const CodedSpec &Spec = codedSpecs()[Kind];
    uint32_t Most = 0;
    for (uint8_t Target : Spec.Tables)
      if (Target != kNoTable)
        Most = std::max(Most, M.Rows[Target]);
    return Most >= (1u << (16 - Spec.Bits)) ? 4 : 2;
  };
  uint64_t Start = Row;
  for (unsigned I = 0; I < kTableCount; ++I) {
    const TableSpec &Spec = tableSpecs()[I];
    if (!Spec.Defined)
      continue;
    uint32_t Offset = 0;
    for (const ColumnSpec &C : Spec.Columns) {
      unsigned Width = 0;
      switch (C.Kind) {
      case ColumnKind::Fixed2:
        Width = 2;
        break;
      case ColumnKind::Fixed4:
        Width = 4;
        break;
      case ColumnKind::String:
        Width = StringWidth;
        break;
      case ColumnKind::Guid:
        Width = GuidWidth;
        break;
      case ColumnKind::Blob:
        Width = BlobWidth;
        break;
      case ColumnKind::Index:
        Width = IndexWidth(C.Target);
        break;
      case ColumnKind::Coded:
        Width = CodedWidth(C.Target);
        break;
      }
      M.Columns[I].emplace_back(uint8_t(Offset), uint8_t(Width));
      Offset += Width;
    }
    M.RowSize[I] = Offset;
    M.TableStart[I] = uint32_t(Start);
    Start += uint64_t(M.Rows[I]) * Offset;
  }
  if (Start > T.size())
    return fail(M.TablesOffset, "the tables' " + llvm::Twine(Start) +
                                    " bytes run past the stream's " +
                                    llvm::Twine(T.size()));
  return std::move(M);
}

} // namespace neverd::cil
