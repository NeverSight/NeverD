//===- Limits.h - Lifting work limits -------------------------*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// Bounds on the operations and data flow of individual lifted routines.
//===----------------------------------------------------------------------===//

#ifndef NEVERD_LIFT_LIMITS_H
#define NEVERD_LIFT_LIMITS_H

#include <cstddef>

namespace neverd::limits::lift {

/// The 16-bit listing counts instructions. A single arithmetic instruction
/// expands to a result, its flags and several intermediate values. Limit
/// the expanded routine and the live-word sets propagated along its edges.
inline constexpr size_t kMaxNEWordOperations = 65536;
inline constexpr size_t kMaxNEWordSlots = 256;

} // namespace neverd::limits::lift

#endif // NEVERD_LIFT_LIMITS_H
