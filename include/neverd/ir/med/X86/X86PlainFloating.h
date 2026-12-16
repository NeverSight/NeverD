//===- X86PlainFloating.h - Scalar SSE as C's operations --------*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// A source view reads the scalar SSE instructions of a function that leaves
/// the floating environment alone as C's operations (X86FloatingEnvironment.h).
///
//===----------------------------------------------------------------------===//

#ifndef NEVERD_IR_MED_X86_X86PLAINFLOATING_H
#define NEVERD_IR_MED_X86_X86PLAINFLOATING_H

#include "neverd/Common.h"

#include <functional>

namespace neverd {

struct BinaryImage;
struct MedFunc;

/// Rewrites each scalar SSE instruction of \p Func that x86PlainFloating
/// reads as C's operation, where \p Func itself neither reads nor sets SSE's
/// environment. That rules out x86FloatingEnvironmentUse, and calls to a
/// routine isFloatingEnvironmentRoutine names, which \p Image resolves
/// through its symbols and imports.
///
/// The instruction's numerical-state intrinsic becomes the FLOAT operation,
/// and its MXCSR read and its write of the MXCSR it leaves go away. A
/// comparison's flags become the comparison's outcomes. An instruction whose
/// MXCSR or result is read anywhere else keeps its intrinsic.
///
/// \p NewTemp numbers the temporaries the rewrite adds. Returns whether it
/// rewrote an instruction.
bool readX86FloatingAsC(MedFunc &Func, Arch Architecture, BinaryFormat Format,
                        const BinaryImage *Image,
                        const std::function<int()> &NewTemp);

} // namespace neverd

#endif // NEVERD_IR_MED_X86_X86PLAINFLOATING_H
