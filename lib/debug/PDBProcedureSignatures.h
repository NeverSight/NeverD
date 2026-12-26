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

#include "llvm/ADT/STLFunctionalExtras.h"
#include "llvm/DebugInfo/CodeView/CodeView.h"
#include "llvm/DebugInfo/CodeView/TypeIndex.h"

#include <cstdint>

namespace llvm::pdb {
class PDBFile;
} // namespace llvm::pdb

namespace neverd::pdb_loader_detail {

/// The type a simple index stands for, or null.
TypeRef primitiveType(llvm::codeview::TypeIndex Index, uint16_t PointerBytes);

/// The source convention a CodeView one is, or Unknown.
DebugCallConv debugCallConv(llvm::codeview::CallingConvention Convention);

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
