//===- Limits.h - Component limits and defaults ----------------*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// Resource ceilings, work budgets and defaults owned by this component.
/// Binary layouts and instruction/ABI constants remain with their models.
///
//===----------------------------------------------------------------------===//

#ifndef NEVERD_DECODE_LIMITS_H
#define NEVERD_DECODE_LIMITS_H

#include <cstddef>
#include <cstdint>

namespace neverd::limits::decode {

/// Closed x86 decoder handles retained for reuse across decoder instances.
inline constexpr size_t kDecoderMaxSpare = 16;

/// Byte window for a stripped i386 Linux software bit-count helper. The
/// register-only implementation fits with either a RET or a thunk jump.
inline constexpr size_t kMaxI386HweightBytes = 64;

/// The steps an instruction pattern has at most, the instructions a gap of
/// one takes at most, and how many it takes where it gives no count.
inline constexpr size_t kMaxPatternSteps = 16;
inline constexpr unsigned kMaxPatternGap = 64;
inline constexpr unsigned kDefaultPatternGap = 8;

} // namespace neverd::limits::decode

#endif // NEVERD_DECODE_LIMITS_H
