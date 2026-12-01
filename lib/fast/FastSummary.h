//===- FastSummary.h - What callees take ----------------------*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// What the fast route knows about the functions a call may reach: how many
/// of the convention's integer and floating argument cells each reads, and
/// which never return. The image's own functions are summarized from their
/// bodies before any text is written; an imported routine has what the C
/// library catalog declares.
///
//===----------------------------------------------------------------------===//

#ifndef NEVERD_LIB_FAST_FASTSUMMARY_H
#define NEVERD_LIB_FAST_FASTSUMMARY_H

#include "neverd/Common.h"

#include "llvm/ADT/DenseMap.h"

#include <cstdint>

namespace neverd::fast {

/// The arguments a call or a jump to another function passes, as counts of
/// the convention's integer and floating argument cells, in order.
struct ArgumentShape {
  unsigned Integers = 0;
  unsigned Floats = 0;
  /// It is also passed the address its result goes to, in the register
  /// the convention keeps for that.
  bool ResultAddress = false;
  /// The integer cells among the counted ones that are not passed: the
  /// padding a convention leaves before an argument of two registers. Bit
  /// N is the cell at position N.
  uint8_t Skipped = 0;
};

struct CalleeFacts {
  /// The arguments it takes, when ArgumentsKnown: a stub of an import
  /// nothing is known of has facts without them.
  ArgumentShape Arguments;
  bool ArgumentsKnown = true;
  /// Whether Arguments.ResultAddress was read from the callee's own body.
  /// Where it was not, a caller that sets the register for the call and
  /// reads it nowhere else passes it.
  bool ResultAddressKnown = false;
  /// Further arguments may follow the ones counted.
  bool Variadic = false;
  /// Whether Writes is known, and then the register cells below 64 the
  /// callee, or anything it calls, may write. A caller's value in any other
  /// cell is still there when the call returns, whatever the convention
  /// lets a callee change: compilers that see both rely on it.
  bool WritesKnown = false;
  uint64_t Writes = 0;
};

/// Built between the two passes over the functions; read by every worker.
struct CallFacts {
  /// By function entry, and by the address of a slot an import is bound to.
  llvm::DenseMap<va_t, CalleeFacts> Functions;
  llvm::DenseMap<va_t, CalleeFacts> Slots;
  /// During the first pass: the functions whose facts are still to come,
  /// by entry. What a call passes one of them is settled once its
  /// parameters are known, not guessed from the call.
  const llvm::DenseMap<va_t, size_t> *Later = nullptr;

  const CalleeFacts *find(va_t Target, bool ThroughSlot) const {
    const llvm::DenseMap<va_t, CalleeFacts> &Map =
        ThroughSlot ? Slots : Functions;
    const auto Known = Map.find(Target);
    return Known == Map.end() ? nullptr : &Known->second;
  }
};

} // namespace neverd::fast

#endif // NEVERD_LIB_FAST_FASTSUMMARY_H
