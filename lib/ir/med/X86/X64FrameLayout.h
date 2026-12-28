//===- X64FrameLayout.h - Whose compiler laid a frame out -------*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//

#ifndef NEVERD_LIB_IR_MED_X86_X64FRAMELAYOUT_H
#define NEVERD_LIB_IR_MED_X86_X64FRAMELAYOUT_H

namespace neverd {

struct LowBlock;

/// Whether \p Entry, the first block of a 64-bit Windows function, points the
/// frame pointer below the stack before it takes that room: `lea rbp,
/// [rsp-150h]; sub rsp, 250h`. Only Microsoft's compiler does. Another one
/// takes the room first, since the unwinder and an interrupt may use what lies
/// below the stack pointer.
bool pointsFrameBelowStack(const LowBlock &Entry);

} // namespace neverd

#endif // NEVERD_LIB_IR_MED_X86_X64FRAMELAYOUT_H
