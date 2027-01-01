//===- X86RegistrationFrame.h - Runtime frame coordinates -------*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//

#ifndef NEVERD_IR_MED_X86_X86REGISTRATIONFRAME_H
#define NEVERD_IR_MED_X86_X86REGISTRATIONFRAME_H

#include "neverd/ir/med/MedIR.h"

#include <optional>

namespace neverd {

struct LowFunc;

/// A PE32 source address: alignDown(entry ESP + EntryOffset, Alignment) +
/// AlignedOffset. Alignment one is the ordinary affine coordinate. An aligned
/// establisher must not be collapsed to a constant entry-stack displacement.
struct RegistrationFrameCoordinate {
  int32_t EntryOffset = 0;
  uint32_t Alignment = 1;
  int32_t AlignedOffset = 0;
};

/// Project the checked LowIR frame contract without reinterpreting its state
/// graph. A metadata-only or incomplete realigned frame has no coordinate.
std::optional<RegistrationFrameCoordinate>
realignedRegistrationFrameCoordinate(const ExceptionFunction &EH,
                                     const RegistrationStateAnalysis *State);

/// Source coordinate for a complete fixed or realigned C++ frame. Native
/// runtime displacements additionally require cxxSourceFrameOffset().
std::optional<RegistrationFrameCoordinate>
cxxRegistrationFrameCoordinate(const ExceptionFunction &EH,
                               const RegistrationStateAnalysis *State);

/// Coordinate after binding a shared helper's independently replayed physical
/// frame to the current MedIR operations. Original source receipts alone still
/// cannot authorize this projection.
std::optional<RegistrationFrameCoordinate>
cxxRegistrationFrameCoordinate(const MedFunc &Function);

/// Whether the `ret` at \p Address of \p Func, a frame in the decompile view,
/// goes back to the runtime that called its filter or to the `call` of its
/// `__finally` body, not out of the function.
bool isRegistrationDisplayRuntimeReturn(const MedFunc &Func, va_t Address);
bool isRegistrationDisplayRuntimeReturn(const LowFunc &Func, va_t Address);

/// The link read or written by a complete access to the 32-bit exception
/// registration list at fs:[0], or null for any other operation.
const MedVar *x86RegistrationLink(const MedOp &Op);

/// The continuation the C++ catch return \p Op of \p Func transfers to, as a
/// native proof records it or, in the decompile view, as the catch's own code
/// names it; null when \p Op returns from no catch.
const RegistrationCxxContinuation *registrationCatchReturn(const MedFunc &Func,
                                                           const MedOp &Op);

/// Coordinate of a source-frame runtime definition. Callback ESP is a
/// separate invocation's stack and deliberately has no parent coordinate.
std::optional<RegistrationFrameCoordinate>
registrationRootFrameCoordinate(const MedFunc &Func, const MedOp &Op);

} // namespace neverd

#endif // NEVERD_IR_MED_X86_X86REGISTRATIONFRAME_H
