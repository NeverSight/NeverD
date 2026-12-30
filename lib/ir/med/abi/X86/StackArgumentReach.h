//===- StackArgumentReach.h - Addressed stack arguments ---------*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//

#ifndef NEVERD_LIB_IR_MED_ABI_X86_STACKARGUMENTREACH_H
#define NEVERD_LIB_IR_MED_ABI_X86_STACKARGUMENTREACH_H

#include "neverd/ir/med/MedStackAlignment.h"

#include "llvm/ADT/STLFunctionalExtras.h"

#include <cstdint>
#include <optional>
#include <set>

namespace neverd::med_calling_conv_detail {

/// What an operation does with a stack address among its inputs.
enum class StackAddressUse {
  Access,  ///< Loads or stores at it.
  Derive,  ///< Makes another value of it, which may be an address too.
  Compare, ///< Learns something about it that is no address.
  Release, ///< Hands it to something that may use it from then on.
};

/// How \p Op uses the address in its input \p Input.
StackAddressUse stackAddressUse(const MedOp &Op, unsigned Input);

/// STMXCSR retains its memory destination as an intrinsic. Only a complete
/// ordinary state save proves an overwrite of the four destination bytes.
bool storesMXCSR(const MedOp &Op);

/// Which words above its return address an i386 function uses.  Offsets count
/// from the stack pointer it was entered with.
struct StackArgumentReach {
  /// The words it loads or stores by a place it names.
  std::set<int64_t> Named;
  /// Words accessed through a choice of fixed argument addresses need
  /// physical storage. Only reads establish the incoming parameter count.
  std::set<int64_t> Selected;
  std::optional<int64_t> LastSelectedRead;
  /// The words whose address it hands to something else.
  std::set<int64_t> Released;
  /// The lowest word it goes on from by an address it computes, as one that
  /// walks an argument list or indexes an array does.
  std::optional<int64_t> Walked;

  /// The first word whose address goes further than the function says: past it
  /// anything may be reached that a caller pushed.
  std::optional<int64_t> addressedFrom() const;
  /// The first word past which only the callers know how many there are.  A
  /// parameter whose address it hands out it mostly names too, but never the
  /// first word of an argument list.
  std::optional<int64_t> openFrom() const;
};

/// Finds out what \p Func does with the words its caller passed on the stack,
/// whose places \p Places gives. \p ReadOffset follows the same address
/// carriers as the parameter detector for instruction-owned reads.
StackArgumentReach stackArgumentReach(
    const MedFunc &Func, EntryStackOffsetProof &Places,
    llvm::function_ref<std::optional<int64_t>(const MedVar &)> ReadOffset);

} // namespace neverd::med_calling_conv_detail

#endif // NEVERD_LIB_IR_MED_ABI_X86_STACKARGUMENTREACH_H
