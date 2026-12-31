//===- PDBDataDeclarations.h - The objects a PDB declares -----*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// The data objects the symbol records of a PDB declare. A public symbol
/// says where a name lies and no more; the record of a variable gives its
/// type too, and names the static ones, which have no public symbol.
///
//===----------------------------------------------------------------------===//

#ifndef NEVERD_LIB_DEBUG_PDBDATADECLARATIONS_H
#define NEVERD_LIB_DEBUG_PDBDATADECLARATIONS_H

#include "PDBStreamBytes.h"
#include "PDBTypeStream.h"

#include "llvm/ADT/ArrayRef.h"
#include "llvm/DebugInfo/CodeView/TypeIndex.h"

#include <cstdint>
#include <string>
#include <vector>

namespace neverd::pdb_loader_detail {

/// An object at a place of a program.
struct DataDeclaration {
  uint16_t Section = 0;
  uint32_t Offset = 0;
  /// The record that names it among the symbol records: that with the first
  /// name in order, where objects of several names share one place.
  uint32_t Record = 0;
  /// None where the records of the place state different types.
  llvm::codeview::TypeIndex Type;
};

/// The objects of a program by their places.
class DataDeclarations {
public:
  DataDeclarations() = default;
  /// Those that stream \p SymbolRecords of \p File declares.
  DataDeclarations(const llvm::pdb::PDBFile &File, uint32_t SymbolRecords);

  llvm::ArrayRef<DataDeclaration> objects() const { return Objects; }
  /// How many of them begin at or before \p Offset of \p Section, or in a
  /// section before it.
  size_t countThrough(uint16_t Section, uint32_t Offset) const;
  std::string name(const DataDeclaration &Object) const;

private:
  llvm::StringRef nameIn(uint32_t Record, PDBStreamBytes::Room &Copy) const;

  PDBStreamBytes Records;
  std::vector<DataDeclaration> Objects;
};

/// What an object of some type takes.
struct ObjectExtent {
  /// Zero where the file does not say.
  uint64_t Bytes = 0;
  /// The type is only named at its index: that of the record that names it.
  llvm::codeview::TypeIndex Named;
};

/// The extent of an object of \p Type, whose pointers take \p PointerBytes.
ObjectExtent objectExtent(PDBTypeStream::Reader &Types,
                          llvm::codeview::TypeIndex Type,
                          uint16_t PointerBytes);

} // namespace neverd::pdb_loader_detail

#endif // NEVERD_LIB_DEBUG_PDBDATADECLARATIONS_H
