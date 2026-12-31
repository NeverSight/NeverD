//===- X64ArgumentBytes.h - Local low bytes of arguments --------*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// Whole-register transfers of a low byte written within an x64 function.
///
//===----------------------------------------------------------------------===//

#ifndef NEVERD_LIB_IR_LOW_X86_X64ARGUMENTBYTES_H
#define NEVERD_LIB_IR_LOW_X86_X64ARGUMENTBYTES_H

#include "neverd/ir/low/CallRegisterBody.h"
#include "neverd/ir/low/CallRegisterEffects.h"

namespace neverd {

/// Before joining plain steps, identify results whose low byte cannot
/// depend on the incoming argument. The use width is decided by liveness.
void markX64ArgumentBytes(const BinaryImage &Img, CallRegisterBodyView F,
                          GPRFamilyMask Partial, LocalRegisterEffect &Effect);

} // namespace neverd

#endif // NEVERD_LIB_IR_LOW_X86_X64ARGUMENTBYTES_H
