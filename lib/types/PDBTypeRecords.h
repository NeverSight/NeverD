//===- PDBTypeRecords.h - The type records of a PDB, by index ---*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// The type records of a PDB by index: what the records of its classes, unions
/// and enumerations state, read once for all of them, and the members their
/// lists hold.  A large program has hundreds of thousands of records, and
/// laying its classes out reads most of them several times over.
///
//===----------------------------------------------------------------------===//

#ifndef NEVERD_LIB_TYPES_PDBTYPERECORDS_H
#define NEVERD_LIB_TYPES_PDBTYPERECORDS_H

#include "llvm/ADT/ArrayRef.h"
#include "llvm/ADT/StringRef.h"
#include "llvm/DebugInfo/CodeView/CVRecord.h"
#include "llvm/DebugInfo/CodeView/TypeIndex.h"

#include <cstdint>
#include <vector>

namespace llvm::pdb {
class TpiStream;
} // namespace llvm::pdb

namespace neverd::types {

/// The records stay in the file, which must outlive this.
class PDBTypeRecords {
public:
  explicit PDBTypeRecords(const llvm::pdb::TpiStream &Tpi);

  /// The record of \p Index: an empty one, of no kind, where the stream holds
  /// none.
  llvm::codeview::CVType get(llvm::codeview::TypeIndex Index) const;

  /// What the record of a class, a union or an enumeration states.
  struct Named {
    llvm::StringRef Name;
    /// Empty where the record gives none.
    llvm::StringRef UniqueName;
    uint64_t Size = 0;
    llvm::codeview::TypeIndex Members;
    /// The integer an enumeration is.
    llvm::codeview::TypeIndex Underlying;
    llvm::codeview::TypeLeafKind Kind{};
    /// It declares the type, which another record may define.
    bool Forward = false;
    llvm::codeview::TypeIndex Index;

    bool isEnum() const { return Kind == llvm::codeview::LF_ENUM; }
    bool isUnion() const { return Kind == llvm::codeview::LF_UNION; }
    bool isClass() const { return !isEnum() && !isUnion(); }
  };
  /// Parsed classes, unions and enumerations in their original stream order.
  llvm::ArrayRef<Named> namedRecords() const { return NamedRecords; }

  /// That of \p Index; null for a record of another kind or a malformed one.
  const Named *named(llvm::codeview::TypeIndex Index) const;

  /// What a class or an enumeration lists of itself, in order.  Its functions,
  /// static members and nested types are left out.
  struct MemberList {
    struct Field {
      enum class Kind : uint8_t {
        Data,
        /// A base class, which has no name of its own.
        Base,
        /// The pointer to the class's virtual functions.
        Functions,
      };
      llvm::StringRef Name;
      llvm::codeview::TypeIndex Type;
      uint64_t Offset = 0;
      Kind Is = Kind::Data;
    };
    struct Value {
      llvm::StringRef Name;
      uint64_t Bits = 0;
    };
    std::vector<Field> Fields;
    std::vector<Value> Values;
  };
  /// The members of the list \p List and of those it continues in, up to the
  /// first malformed one.
  MemberList members(llvm::codeview::TypeIndex List) const;

private:
  void readNamed();

  uint32_t First = 0;
  /// Where each record begins, with its prefix.
  std::vector<const uint8_t *> Records;
  /// The classes, unions and enumerations, and for each record one more than
  /// its place among them, or zero.
  std::vector<Named> NamedRecords;
  std::vector<uint32_t> NamedPlaces;
};

} // namespace neverd::types

#endif // NEVERD_LIB_TYPES_PDBTYPERECORDS_H
