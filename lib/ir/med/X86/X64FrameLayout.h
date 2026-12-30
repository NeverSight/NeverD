//===- X64FrameLayout.h - Whose compiler laid a frame out -------*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//

#ifndef NEVERD_LIB_IR_MED_X86_X64FRAMELAYOUT_H
#define NEVERD_LIB_IR_MED_X86_X64FRAMELAYOUT_H

#include "llvm/ADT/ArrayRef.h"

namespace neverd {

struct BinaryImage;
struct LowBlock;

/// Whether \p Entry, the first block of a 64-bit Windows function, points the
/// frame pointer below the stack before it takes that room: `lea rbp,
/// [rsp-150h]; sub rsp, 250h`. Only Microsoft's compiler does. Another one
/// takes the room first, since the unwinder and an interrupt may use what lies
/// below the stack pointer.
bool pointsFrameBelowStack(const LowBlock &Entry);

/// Whether \p Code, the 64-bit code of a function of \p Image, moves and
/// computes between two registers with the instructions that Microsoft's
/// compiler and assembler take. Each has two encodings. Theirs loads the first
/// register from the second one, `8B C1` for `mov eax, ecx`; LLVM's and GNU's
/// tools store the second one to the first, `89 C8`. False where the function
/// has none of them.
bool encodesLikeMicrosoft(llvm::ArrayRef<LowBlock> Code,
                          const BinaryImage &Image);

} // namespace neverd

#endif // NEVERD_LIB_IR_MED_X86_X64FRAMELAYOUT_H
