//===- MedArgumentReach.h - Bytes read through an argument -----*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// What a function's own body tells of the memory it reaches through an address
/// one of its arguments holds.
///
//===----------------------------------------------------------------------===//

#ifndef NEVERD_IR_MED_PASS_MEDARGUMENTREACH_H
#define NEVERD_IR_MED_PASS_MEDARGUMENTREACH_H

#include "neverd/ir/med/MedIR.h"

#include "llvm/ADT/ArrayRef.h"

#include <cstddef>
#include <cstdint>
#include <optional>
#include <utility>

namespace neverd {

struct TargetRegInfo;

struct ArgumentAccess {
  std::pair<int64_t, int64_t> Bytes;
  /// Comparing an address or counting elements can observe its value
  /// without reaching another byte. A bounded extent alone does not let
  /// the caller change the address's low bits.
  bool ReadsNumber;
};

/// The extent, relative to the address the Win64 argument register at
/// \p Position holds at \p Callee's entry, of the loads and stores that add a
/// constant to it: an empty one where there are none.
///
/// There is no answer unless every other use tells nothing of the bytes there.
/// A comparison does not, nor does the number of elements between the address
/// and one of another register of \p Addresses, the positions the caller passes
/// addresses in: a loop that counts them reaches the elements from the other
/// end. A body that stores or returns the address, reads through a join of it
/// or at a run-time index, computes with a part of it, or passes it to a call
/// or an intrinsic may reach anything. The plain difference of two addresses
/// is an index as well: a copy reads its source at `[rcx + (rdx - rcx)]`.
///
/// So may whatever takes over while a register it can read still holds the
/// address: a jump out, an intrinsic, and a call unless it lists the registers
/// its callee reads. A register calls preserve is not a callee's to read.
/// Operations that source elimination marked dead ran in the original, so they
/// count. \p Budget bounds the work and is shared by all queries.
std::optional<ArgumentAccess> argumentReach(const MedFunc &Callee,
                                            const TargetRegInfo &TRI,
                                            unsigned Position,
                                            llvm::ArrayRef<unsigned> Addresses,
                                            size_t &Budget);

} // namespace neverd

#endif // NEVERD_IR_MED_PASS_MEDARGUMENTREACH_H
