//===- CILMetadata.h - The metadata of a CLI assembly -----------*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// Read the metadata of a CLI (.NET) assembly as ECMA-335 lays it out: the
/// CLI header a PE image's fifteenth data directory names, the metadata root
/// (BSJB) and its streams, the table stream's rows (CILTables.def) and the
/// string, user string, GUID and blob heaps, and each method's body. Every
/// read is bounded (loader/Limits.h) and a malformed assembly fails with
/// where and why.
//===----------------------------------------------------------------------===//

#ifndef NEVERD_LOADER_CIL_CILMETADATA_H
#define NEVERD_LOADER_CIL_CILMETADATA_H

#include "llvm/ADT/ArrayRef.h"
#include "llvm/ADT/StringRef.h"
#include "llvm/Support/Error.h"

#include <array>
#include <cstdint>
#include <optional>
#include <string>
#include <vector>

namespace neverd::cil {

/// A metadata table, by its number.
enum class Table : uint8_t {
#define NEVERD_CIL_TABLE(Number, Name, ...) Name = Number,
#include "neverd/loader/CIL/CILTables.def"
};

/// The number of tables a table stream may hold rows of.
inline constexpr unsigned kTableCount = 0x2D;

/// The name ECMA-335 gives table \p T.
llvm::StringRef tableName(Table T);

/// A coded index's kind.
enum class CodedIndex : uint8_t {
#define NEVERD_CIL_CODED_INDEX(Name, Bits, ...) Name,
#include "neverd/loader/CIL/CILTables.def"
};

/// A row of a table: the table and its one-based row number. Row 0 is no
/// row (a null reference).
struct RowRef {
  Table Of = Table::Module;
  uint32_t Row = 0;
  explicit operator bool() const { return Row != 0; }
  /// The metadata token naming it (table number in the top byte).
  uint32_t token() const { return uint32_t(Of) << 24 | Row; }
};

/// One exception-handling clause of a method body (II.25.4.6).
struct ExceptionClause {
  enum class Kind : uint8_t { Catch = 0, Filter = 1, Finally = 2, Fault = 4 };
  Kind Flags = Kind::Catch;
  uint32_t TryOffset = 0, TryLength = 0;
  uint32_t HandlerOffset = 0, HandlerLength = 0;
  /// A catch clause's type token, or a filter's code offset.
  uint32_t ClassTokenOrFilterOffset = 0;
};

/// A method body (II.25.4): its header's facts, its code and its clauses.
struct MethodBody {
  uint16_t MaxStack = 0;
  /// The StandAloneSig token of its locals, or 0.
  uint32_t LocalsToken = 0;
  bool InitLocals = false;
  /// Where its code starts in the file, and the code.
  uint64_t CodeOffset = 0;
  llvm::ArrayRef<uint8_t> Code;
  std::vector<ExceptionClause> Clauses;
};

class References;

/// An assembly's metadata. It views the bytes it was read from, which must
/// outlive it.
class Metadata {
public:
  /// The runtime version string (`v4.0.30319`), the CLI header's flags and
  /// entry point token.
  std::string Version;
  uint32_t Flags = 0;
  uint32_t EntryPointToken = 0;
  /// The assemblies its references name where the caller gave them, which
  /// say what another assembly's types are (References); null otherwise.
  const References *Referenced = nullptr;

  /// The rows of \p T.
  uint32_t rows(Table T) const { return Rows[size_t(T)]; }
  /// The value of column \p Column of row \p Row (one-based) of \p T: a
  /// fixed field's value, a heap index, a row number or a coded index's
  /// encoded value. Asserts that the row and column exist.
  uint32_t cell(Table T, uint32_t Row, unsigned Column) const;
  /// The row a coded index of kind \p Kind with value \p Value names, or an
  /// error for a tag no table takes or a row past the table.
  llvm::Expected<RowRef> decode(CodedIndex Kind, uint32_t Value) const;
  /// The row a simple index into \p T names (the value itself), or an error
  /// for a row past the table; RowRef{T, 0} for a null index.
  llvm::Expected<RowRef> index(Table T, uint32_t Value) const;

  /// The string at \p Index of the string heap, the blob at \p Index of the
  /// blob heap (its length read), and the user string at \p Index of the
  /// user string heap as UTF-8.
  llvm::Expected<llvm::StringRef> string(uint32_t Index) const;
  llvm::Expected<llvm::ArrayRef<uint8_t>> blob(uint32_t Index) const;
  llvm::Expected<std::string> userString(uint32_t Index) const;
  /// The UTF-16 code units of the user string at \p Index.
  llvm::Expected<std::vector<uint16_t>> userStringUnits(uint32_t Index) const;

  /// The \p Bytes bytes the file holds at relative virtual address \p RVA
  /// (a field's initial data, II.22.18).
  llvm::Expected<llvm::ArrayRef<uint8_t>> rvaBytes(uint32_t RVA,
                                                   uint32_t Bytes) const;

  /// The body of the method at relative virtual address \p RVA.
  llvm::Expected<MethodBody> methodBody(uint32_t RVA) const;

  /// The rows of \p T whose list column \p Column of row \p Row owns: from
  /// that row's value to the next row's, or to the end of the target table
  /// (TypeDef's fields and methods, MethodDef's parameters).
  std::pair<uint32_t, uint32_t> ownedRange(Table T, uint32_t Row,
                                           unsigned Column) const;

private:
  friend llvm::Expected<Metadata> readMetadata(llvm::ArrayRef<uint8_t>);
  llvm::ArrayRef<uint8_t> File;
  llvm::ArrayRef<uint8_t> Strings, UserStrings, Guids, Blobs, Tables;
  uint64_t StringsOffset = 0, UserStringsOffset = 0, BlobsOffset = 0,
           TablesOffset = 0;
  std::array<uint32_t, kTableCount> Rows{};
  /// Each table's first byte in Tables and its row size; each column's
  /// offset in its row and width.
  std::array<uint32_t, kTableCount> TableStart{}, RowSize{};
  std::array<std::vector<std::pair<uint8_t, uint8_t>>, kTableCount> Columns;
  /// The file's sections, to find an RVA's bytes: virtual address, virtual
  /// size, file offset, file size.
  struct Section {
    uint32_t VirtualAddress, VirtualSize, FileOffset, FileSize;
  };
  std::vector<Section> Sections;
  llvm::Expected<uint64_t> fileOffset(uint32_t RVA, uint32_t Bytes) const;
};

/// The metadata of the CLI assembly \p File holds (a PE image). Fails for a
/// file without a CLI header and for malformed metadata, naming where.
llvm::Expected<Metadata> readMetadata(llvm::ArrayRef<uint8_t> File);

/// Whether \p File is a PE image with a CLI header.
bool isCLIAssembly(llvm::ArrayRef<uint8_t> File);

} // namespace neverd::cil

#endif // NEVERD_LOADER_CIL_CILMETADATA_H
