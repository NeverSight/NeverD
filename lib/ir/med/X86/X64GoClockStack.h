//===- X64GoClockStack.h - Space for the Go clock switch -------*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// Bound the local arm of a Linux/amd64 Go clock call that may run on g0.
///
//===----------------------------------------------------------------------===//

#ifndef NEVERD_IR_MED_X86_X64GOCLOCKSTACK_H
#define NEVERD_IR_MED_X86_X64GOCLOCKSTACK_H

#include <cstddef>
#include <cstdint>
#include <optional>

namespace neverd {
struct BinaryImage;
struct LowFunc;
struct MedFunc;
struct MedOp;
struct MedVar;

namespace x64_go_clock {
/// Reserve the time buffer, alignment slack and physical return word for
/// the local path. The store itself must still use the selected SSA stack.
std::optional<int64_t> frameBytes(const MedFunc &Func, const LowFunc *Source,
                                  const BinaryImage &Image, const MedOp &Call,
                                  const MedVar &SP, size_t &Remaining);
} // namespace x64_go_clock
} // namespace neverd

#endif // NEVERD_IR_MED_X86_X64GOCLOCKSTACK_H
