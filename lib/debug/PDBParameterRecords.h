//===- PDBParameterRecords.h - Parameters by their records ---*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// The type of a procedure lists the parameters its source declares.  The
/// records inside the procedure name those its code has, and say where each
/// is.
///
//===----------------------------------------------------------------------===//

#ifndef NEVERD_LIB_DEBUG_PDBPARAMETERRECORDS_H
#define NEVERD_LIB_DEBUG_PDBPARAMETERRECORDS_H

#include "llvm/ADT/ArrayRef.h"
#include "llvm/ADT/StringRef.h"
#include "llvm/DebugInfo/CodeView/CVRecord.h"
#include "llvm/DebugInfo/CodeView/CodeView.h"
#include "llvm/DebugInfo/CodeView/TypeIndex.h"

#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <vector>

namespace neverd::pdb_loader_detail {

/// A parameter as the records of its procedure describe it.
struct ParameterRecord {
  std::string Name;
  llvm::codeview::TypeIndex Type;
  /// Which argument's register has it at the entry, counted from zero.
  std::optional<unsigned> Position;
  /// It is given in a place no record names: one whose address is taken is
  /// in memory throughout, and one of several members is split up first.
  bool Given = false;
  /// That register has its address, as of a record that passes by reference.
  bool Pointed = false;

  /// Whether the code is given it. One that has no place, or is first in a
  /// register later on, holds nothing at the entry.
  bool isPassed() const { return Position || Given; }
};

/// Whether clang names \p Parameter as it names an int that code of C++ takes
/// and its source does not declare: whether a constructor is to construct the
/// virtual bases of its class too, and whether a destructor is to free its
/// object.  Neither is in the type of the procedure, as they are in the types
/// Microsoft's compiler writes.
bool isImplicitFlag(llvm::StringRef Parameter);

/// The parameter of a procedure that isImplicitFlag names.
struct ImplicitFlag {
  /// ParameterRecord::Position.
  std::optional<unsigned> Position;
  /// How many parameters the procedure has records of, this one included.
  /// None: it has no such parameter.
  unsigned Recorded = 0;

  auto operator<=>(const ImplicitFlag &) const = default;

  /// Whether it is no parameter of the source's, which may have the name too,
  /// where the type lists \p Listed, the object among them, and argument
  /// \p Next is the first after what those take.
  bool follows(unsigned Listed, unsigned Next) const {
    return Position ? *Position == Next : Recorded > Listed;
  }
};

/// Gathers the parameters of one procedure from the records inside it.
class ParameterRecords {
public:
  /// The procedure begins at \p Offset of section \p Section.
  ParameterRecords(uint16_t Section, uint32_t Offset)
      : Section(Section), Offset(Offset) {}

  /// Takes the next record.
  void read(const llvm::codeview::CVSymbol &Record);
  /// Takes a parameter that a record of an older form puts in memory.
  void addInMemory(std::string Name, llvm::codeview::TypeIndex Type);

  /// The parameters so far, in the order they are declared.
  llvm::ArrayRef<ParameterRecord> parameters() const { return Parameters; }
  std::vector<ParameterRecord> passed() const;
  ImplicitFlag implicitFlag() const;

private:
  void place(std::optional<unsigned> Position, bool Given);

  uint16_t Section;
  uint32_t Offset;
  /// The inlined calls open here. Their parameters are not the procedure's.
  unsigned InlineSites = 0;
  /// The next place is the first of the last parameter.
  bool Open = false;
  std::vector<ParameterRecord> Parameters;
};

/// Whether \p Passed are all a procedure for x64 takes, but for the address
/// of room for its result where that is argument \p ResultAddress: each is
/// where those before it leave the next place.
bool arriveInOrder(llvm::ArrayRef<ParameterRecord> Passed,
                   std::optional<unsigned> ResultAddress);

/// The \p Listed parameters a type declares, by the ones \p Records names,
/// null for one no record names. \p Ahead arguments pass before the first.
std::vector<const ParameterRecord *>
declaredParameters(llvm::ArrayRef<const ParameterRecord *> Records,
                   size_t Listed, unsigned Ahead);

} // namespace neverd::pdb_loader_detail

#endif // NEVERD_LIB_DEBUG_PDBPARAMETERRECORDS_H
