//===- SBFCallXPath.h - Path-conditional CALLX bounds -----------*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//

#ifndef NEVERD_SBF_ANALYSIS_SBFCALLXPATH_H
#define NEVERD_SBF_ANALYSIS_SBFCALLXPATH_H

#include "llvm/ADT/ArrayRef.h"
#include "llvm/Support/Error.h"

#include <cstddef>
#include <optional>

namespace neverd::sbf {
struct SBFProgram;

/// Bound a CALLX if execution follows these consecutive instruction slots in a
/// single frame. Start with unknown registers and use only immutable image
/// loads. An absent target denotes insufficient facts. A bound by itself does
/// not establish that execution can reach the first slot or take this path.
llvm::Expected<std::optional<size_t>>
proveCallXPath(const SBFProgram &Program, llvm::ArrayRef<unsigned> Slots);
} // namespace neverd::sbf

#endif // NEVERD_SBF_ANALYSIS_SBFCALLXPATH_H
