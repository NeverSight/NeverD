//===- PDBTypeStream.h - Type records of a PDB by index -------*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// Finds the records of a PDB's type stream by their indices, where they lie
/// in the file: nothing is read before a record is asked for and nothing is
/// kept of one, so what needs a few facts of many types takes no more than
/// their records. Any number of threads read one stream, each through a
/// reader of its own.
///
//===----------------------------------------------------------------------===//

#ifndef NEVERD_LIB_DEBUG_PDBTYPESTREAM_H
#define NEVERD_LIB_DEBUG_PDBTYPESTREAM_H

#include "PDBStreamBytes.h"

#include "llvm/ADT/ArrayRef.h"
#include "llvm/ADT/BitVector.h"
#include "llvm/ADT/STLFunctionalExtras.h"
#include "llvm/DebugInfo/CodeView/CVRecord.h"
#include "llvm/DebugInfo/CodeView/TypeIndex.h"

#include <cstdint>
#include <optional>
#include <vector>

namespace llvm::pdb {
class TpiStream;
struct TpiStreamHeader;
} // namespace llvm::pdb

namespace neverd::pdb_loader_detail {

/// A type stream's forward declarations and definitions share the same
/// lookup rules as LLVM's TpiStream::findFullDeclForForwardRef. Keep one
/// link per type instead of growing a separate vector in each bucket.
/// The caller serializes access to the stream, which owns the records.
class PDBTypeDefinitionIndex {
public:
  explicit PDBTypeDefinitionIndex(llvm::pdb::TpiStream &Stream);

  /// The matching record in stream order, or none when the declaration
  /// cannot be resolved. A missing name index supplies no definition.
  std::optional<llvm::codeview::TypeIndex>
  find(llvm::codeview::TypeIndex Forward) const;

private:
  llvm::pdb::TpiStream &Types;
  /// Both tables hold type indices. Zero ends a chain, since the stream
  /// only contains non-simple types.
  std::vector<uint32_t> Heads;
  std::vector<uint32_t> Next;
};

/// A stream of type records, by index.
class PDBTypeStream {
public:
  PDBTypeStream() = default;
  /// Stream \p Index of \p File; empty when the file has none of that kind.
  PDBTypeStream(const llvm::pdb::PDBFile &File, uint32_t Index);

  uint32_t count() const { return Past - First; }

  /// Calls \p Visit with the index of each type whose name falls in one of
  /// the \p Wanted buckets and with that bucket, several at once, in no
  /// order.
  void forEachHashed(
      const llvm::BitVector &Wanted,
      llvm::function_ref<void(uint32_t Type, uint32_t Bucket)> Visit) const;
  /// The buckets names fall in, or zero where the file has no such index.
  uint32_t buckets() const { return HashValues ? Buckets : 0; }

  /// Reads records for one thread, quickest in the order of their indices.
  class Reader {
  public:
    explicit Reader(const PDBTypeStream &Types) : Types(Types) {}

    /// The record of \p Type, until the next one is read.
    std::optional<llvm::codeview::CVType> find(llvm::codeview::TypeIndex Type);

  private:
    const PDBTypeStream &Types;
    PDBStreamBytes::Room Copy;
    /// Last record returned. A seek resets Length before walking a run.
    uint32_t At = 0, Offset = 0, Length = 0;
    /// Index of the first run after At in Types.Runs. Zero before a read
    /// and after a failed walk.
    uint32_t NextRun = 0;
    /// The rest of the file block after the last record. Never points
    /// into Copy, which a split prefix or record can overwrite.
    llvm::ArrayRef<uint8_t> Tail;
  };

private:
  struct RunStart {
    uint32_t Type, Offset;
  };

  llvm::ArrayRef<uint8_t> read(uint32_t Offset, uint32_t Size,
                               PDBStreamBytes::Room &Copy) const;
  /// The bytes of the record at \p Offset with its prefix, or zero.
  /// \p Block holds the rest of the file block from the current offset.
  /// On success it advances to the next record or becomes empty.
  uint32_t recordBytes(uint32_t Offset, PDBStreamBytes::Room &Copy,
                       llvm::ArrayRef<uint8_t> &Block) const;
  /// Where each run of records begins, which the file lists every few
  /// thousand bytes, or found by reading every record's length; and where
  /// the file has the hash of every record's name.
  void readRuns(const llvm::pdb::PDBFile &File,
                const llvm::pdb::TpiStreamHeader &Header);

  PDBStreamBytes Stream, Hashes;
  uint32_t First = 0, Past = 0, RecordBytes = 0;
  std::vector<RunStart> Runs;
  bool HashValues = false;
  uint32_t HashOffset = 0, Buckets = 0;
};

} // namespace neverd::pdb_loader_detail

#endif // NEVERD_LIB_DEBUG_PDBTYPESTREAM_H
