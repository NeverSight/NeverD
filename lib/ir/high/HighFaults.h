//===- HighFaults.h - Exceptional transfers from HighIR ---------*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// Fault classification shared by exception structuring and source passes.
///
//===----------------------------------------------------------------------===//

#ifndef NEVERD_IR_HIGH_HIGHFAULTS_H
#define NEVERD_IR_HIGH_HIGHFAULTS_H

#include "neverd/ir/high/HighIR.h"

#include "llvm/ADT/STLFunctionalExtras.h"

#include <cstdint>

namespace neverd {

/// Whether \p Size bytes at \p Address are always there to read, or with
/// \p Write to write, so that the access raises nothing.
using HighQuietAccess = llvm::function_ref<bool(const HighExpr &Address,
                                                uint64_t Size, bool Write)>;
/// Whether what \p Call calls runs apart from the statement that calls it, so
/// that an exception it raises is not one of the statement.
using HighApartCall = llvm::function_ref<bool(const HighExpr &Call)>;
/// Whether running \p S itself, not the statements nested in it, may raise
/// an exception: only integer and boolean work on registers cannot, and with
/// \p Quiet a plain access it names, with \p Apart a call it names.
bool highStmtMayFault(const HighStmt &S, HighQuietAccess Quiet = nullptr,
                      HighApartCall Apart = nullptr);

} // namespace neverd

#endif // NEVERD_IR_HIGH_HIGHFAULTS_H
