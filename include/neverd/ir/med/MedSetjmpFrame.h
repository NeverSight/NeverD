//===- MedSetjmpFrame.h - The frame setjmp saves ----------------*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// The Windows `setjmp` of a table-unwound target takes the calling function's
/// EstablisherFrame after the jump buffer, and `longjmp` unwinds to the frame
/// it finds there. That frame is the one the running function's own unwind
/// tables give it: code compiled from the recovered function has another, so
/// a source view names its own frame instead of the original's address.
///
//===----------------------------------------------------------------------===//

#ifndef NEVERD_IR_MED_MEDSETJMPFRAME_H
#define NEVERD_IR_MED_MEDSETJMPFRAME_H

#include "neverd/ir/med/MedIR.h"

#include "llvm/ADT/StringRef.h"

namespace neverd {

struct BinaryImage;

/// The position of the frame among such a `setjmp`'s arguments.
inline constexpr unsigned kSetjmpFrameArgument = 1;

/// Whether \p Call of \p Func enters an authenticated `setjmp` with \p Frame,
/// its frame argument, exactly \p Func's EstablisherFrame. A null frame, which
/// asks `longjmp` for a jump without an unwind, or any other value is not.
bool passesEstablisherFrame(const BinaryImage &Image, const MedFunc &Func,
                            const MedOp &Call, const MedVar &Frame);

/// The Clang builtin that names the running function's EstablisherFrame on
/// \p TheArch: the frame address on x64, the stack pointer at entry on ARM and
/// ARM64. Empty for any other target.
llvm::StringRef establisherFrameBuiltin(Arch TheArch);

} // namespace neverd

#endif // NEVERD_IR_MED_MEDSETJMPFRAME_H
