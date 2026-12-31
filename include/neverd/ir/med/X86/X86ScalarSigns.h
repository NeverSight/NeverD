//===- X86ScalarSigns.h - Masks read as a scalar's sign ---------*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// Reads a mask that changes the sign of a floating scalar as the operation
/// on that scalar (X86SignMask.h).
///
//===----------------------------------------------------------------------===//

#ifndef NEVERD_IR_MED_X86_X86SCALARSIGNS_H
#define NEVERD_IR_MED_X86_X86SCALARSIGNS_H

#include "neverd/Common.h"

#include <functional>

namespace neverd {

struct BinaryImage;
struct MedFunc;

/// Rewrites each bitwise operation of \p Func on a vector register whose
/// other operand is a sign mask, from read-only data of \p Image, where the
/// register holds one scalar: another scalar operation or a load wrote it
/// there, a Windows caller passed it, or nothing reads the result above that
/// scalar.  The scalar's sign changes by FLOAT_ABS and FLOAT_NEG, which are
/// exact for every bit pattern, and the lanes above it keep the mask: the
/// result has the same bytes as before.
///
/// The parameter the scalar arrived in and the result it leaves in then have
/// the width the mask states, and the text reads `fabs(x)` and `-x`.
///
/// \p NewTemp numbers the temporaries the rewrite adds.  Returns whether it
/// rewrote an operation.
bool readX86SignMasks(MedFunc &Func, Arch Architecture, BinaryFormat Format,
                      const BinaryImage &Image,
                      const std::function<int()> &NewTemp);

} // namespace neverd

#endif // NEVERD_IR_MED_X86_X86SCALARSIGNS_H
