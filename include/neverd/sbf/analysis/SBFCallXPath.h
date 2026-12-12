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
struct MachineState;

/// Bound a CALLX if execution follows these consecutive instruction slots in a
/// single frame. Start with unknown registers and use only immutable image
/// loads. An absent target denotes insufficient facts. A bound by itself does
/// not establish that execution can reach the first slot or take this path.
llvm::Expected<std::optional<size_t>>
proveCallXPath(const SBFProgram &Program, llvm::ArrayRef<unsigned> Slots);

/// Bound a target on a route that may descend into a proven guest callee or
/// resume after a normal return. An explicit exit must match a listed call.
/// A suffix beginning inside a guest has unknown register and memory inputs,
/// except for an automatic frame coordinate. Initial, if supplied, contains
/// only facts separately established at the first slot. The result is
/// conditional on those facts and on the listed control transfers.
///
/// AssumedCallbackStep optionally names one earlier unresolved CALLX. The
/// next slot then specifies a guest entry as a premise of the result. It
/// supplies no register values and cannot bind the queried CALLX itself.
llvm::Expected<std::optional<size_t>>
proveCallXRoute(const SBFProgram &Program, llvm::ArrayRef<unsigned> Slots,
                const MachineState *Initial = nullptr,
                std::optional<size_t> AssumedCallbackStep = std::nullopt);
} // namespace neverd::sbf

#endif // NEVERD_SBF_ANALYSIS_SBFCALLXPATH_H
