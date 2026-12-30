//===- RegistrationFilterBody.h - Inline x86 filters
//-----------------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// A filter in an x86 registration runs on a separate stack and can see
/// its parent's locals. Keep both sets of addresses distinct when folding
/// the body into an __except expression.
///
//===----------------------------------------------------------------------===//

#ifndef NEVERD_IR_HIGH_STRUCTURE_X86_REGISTRATIONFILTERBODY_H
#define NEVERD_IR_HIGH_STRUCTURE_X86_REGISTRATIONFILTERBODY_H

#include "../SEHFilterValues.h"

#include "neverd/ir/Limits.h"

#include <cstddef>
#include <cstdint>
#include <functional>
#include <optional>
#include <vector>

namespace neverd::seh_filter {

/// The runtime stack pointer and its distance from the parent's entry stack.
struct FilterStack {
  VarKey Pointer;
  int64_t Top = 0;
};

struct RegistrationFilterFrame : FilterFrame {
  /// The table supplies the entry even if a shared return precedes it.
  /// A standalone list without a table starts at its first statement.
  std::optional<va_t> Entry;
  /// Whether a callee or a store through another address can reach the frame
  /// word at a distance from the entry stack pointer.  Unset, one can reach any
  /// word that is not private.
  std::function<bool(int64_t)> IsReachable;
  /// Every frame word below this is free while the filter runs.  A value one
  /// expression can only say by keeping it goes there.  Unset, a filter that
  /// has to keep one does not fold.
  std::optional<int64_t> FreeBelow;
  /// The stack the filter runs on, whose words this follows; the ones it hands
  /// out the address of go below FreeBelow too.  Unset for a filter that is a
  /// function of its own.
  std::optional<FilterStack> Stack;
  size_t Budget = limits::ir::kX86SEHFilterValueBudget;
};

/// Return null when no single expression preserves every effect and its order.
ExprPtr foldRegistrationFilterBody(const std::vector<HighStmt> &Body,
                                   const RegistrationFilterFrame &Frame);

} // namespace neverd::seh_filter

#endif // NEVERD_IR_HIGH_STRUCTURE_X86_REGISTRATIONFILTERBODY_H
