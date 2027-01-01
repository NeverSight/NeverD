//===- PDBProcedureSignatures.h - Signatures a PDB states -----*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// Reads the signature of every procedure a PDB describes, from its modules'
/// symbols and its type records, and the type helpers this shares with the
/// PDB loader.
///
//===----------------------------------------------------------------------===//

#ifndef NEVERD_LIB_DEBUG_PDBPROCEDURESIGNATURES_H
#define NEVERD_LIB_DEBUG_PDBPROCEDURESIGNATURES_H

#include "neverd/Common.h"
#include "neverd/debug/DebugContext.h"
#include "neverd/debug/ProcedureSignature.h"
#include "neverd/ir/NdTypes.h"

#include "llvm/ADT/ArrayRef.h"
#include "llvm/ADT/STLFunctionalExtras.h"
#include "llvm/DebugInfo/CodeView/CodeView.h"
#include "llvm/DebugInfo/CodeView/TypeIndex.h"

#include <compare>
#include <cstdint>
#include <optional>

namespace llvm::pdb {
class PDBFile;
} // namespace llvm::pdb

namespace neverd::pdb_loader_detail {

/// The type a simple index stands for, or null.
TypeRef primitiveType(llvm::codeview::TypeIndex Index, uint16_t PointerBytes);

/// The source convention a CodeView one is, or Unknown.
DebugCallConv debugCallConv(llvm::codeview::CallingConvention Convention);

/// What the compiler of a module lets its procedures' types say.
struct ModuleSource {
  /// They say what its procedures take and return. An assembler gives them
  /// all one type, which takes and returns nothing.
  bool DescribesProcedures = true;
  /// Its procedures are called as the platform's C compilers call theirs,
  /// not by rules of a language's own.
  bool PlatformConvention = true;
  /// It passes a record as those do.
  bool PassesRecordsAsC = true;
  /// A procedure no other module sees takes every parameter its type lists.
  /// Other compilers drop the ones such a procedure never reads, so that
  /// those after them move, and no record of theirs says so.
  bool KeepsLocalParameters = false;
  /// A procedure's options say whether a small record it returns comes back
  /// through memory. Other compilers of C++ set them by other rules, and
  /// what decides it, such as a private member, no record of theirs states.
  bool StatesSmallResults = false;
  /// The options of a procedure's type tell of an int it takes that its source
  /// does not declare, or the type lists it. Clang names it among the
  /// procedure's own records alone (isImplicitFlag).
  bool StatesFlags = false;
  /// A record that a procedure takes by address has the type of a pointer in
  /// the procedure's own records. Other compilers' have the record's type
  /// then too, in the place where a register points.
  bool PointsToParameters = false;

  auto operator<=>(const ModuleSource &) const = default;
};

/// What the symbol \p Record of \p Kind says of the source of the procedures
/// after it, or none if it is no record of a compiler.
std::optional<ModuleSource> moduleSource(llvm::codeview::SymbolKind Kind,
                                         llvm::ArrayRef<uint8_t> Record);

/// ProcedureSignature::MayLackParameters of a procedure whose symbol is of
/// \p Kind, in a module of \p Source.
inline bool mayLackParameters(llvm::codeview::SymbolKind Kind,
                              const ModuleSource &Source) {
  return !Source.KeepsLocalParameters &&
         Kind != llvm::codeview::SymbolKind::S_GPROC32 &&
         Kind != llvm::codeview::SymbolKind::S_GPROC32_ID;
}

/// Whether a record of \p Bytes is one the Microsoft conventions return in a
/// register unless its class forbids it.
inline bool fitsRegister(uint64_t Bytes) {
  return Bytes == 1 || Bytes == 2 || Bytes == 4 || Bytes == 8;
}

/// How the record of \p Bytes that a procedure of \p Source returns comes
/// back: ByReference in room whose address its caller passes, ByValue as its
/// size says, and Microsoft where nothing tells. \p Instance says whether the
/// procedure is called on an object, \p Options is of its type.
NdRecordPassing returnedRecordPassing(const ModuleSource &Source, bool Instance,
                                      llvm::codeview::FunctionOptions Options,
                                      uint64_t Bytes);

/// The signatures the modules of \p File state of their procedures.
/// \p AddressOf gives the address of an offset in one of the image's
/// sections, or zero. It reads \p File's streams where they lie and shares
/// no reader with it, so it leaves what is open on the file alone.
ProcedureSignatures readProcedureSignatures(
    llvm::pdb::PDBFile &File,
    llvm::function_ref<va_t(uint16_t Section, uint32_t Offset)> AddressOf,
    uint16_t PointerBytes);

} // namespace neverd::pdb_loader_detail

#endif // NEVERD_LIB_DEBUG_PDBPROCEDURESIGNATURES_H
