//===- IndexedMemory.h - Indexed ELF memory addresses -----------*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// Identify the data object reached by a bounded memory operation.
///
//===----------------------------------------------------------------------===//

#ifndef NEVERD_LIB_IR_MED_LOWER_INDEXEDMEMORY_H
#define NEVERD_LIB_IR_MED_LOWER_INDEXEDMEMORY_H

#include "neverd/Common.h"

#include "llvm/ADT/STLFunctionalExtras.h"

namespace neverd {
class ELFIndexedData;
struct BinaryImage;
struct MedFunc;
struct MedOp;
struct MedVar;

void recoverIndexedMemory(
    MedFunc &Func, const BinaryImage &Image, const ELFIndexedData *SharedData,
    int &NextVarId, llvm::function_ref<const MedOp *(const MedVar &)> Def,
    llvm::function_ref<bool(va_t, uint64_t)> InDispatchTable);
} // namespace neverd

#endif // NEVERD_LIB_IR_MED_LOWER_INDEXEDMEMORY_H
