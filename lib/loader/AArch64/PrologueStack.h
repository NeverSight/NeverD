//===- PrologueStack.h - What AArch64 code takes of the stack -*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// How far the instructions of an AArch64 prologue move the stack pointer.
///
//===----------------------------------------------------------------------===//

#ifndef NEVERD_LIB_LOADER_AARCH64_PROLOGUESTACK_H
#define NEVERD_LIB_LOADER_AARCH64_PROLOGUESTACK_H

#include "neverd/Common.h"

#include <cstdint>
#include <optional>

namespace neverd {

struct BinaryImage;

/// The bytes the prologue of the function of \p Image from \p Begin to \p End
/// moves the stack pointer down by.  It goes on past \p FrameSet, where the
/// frame pointer stands, up to the first instruction that branches or gives
/// room back.  None where one of its instructions changes the stack pointer by
/// an amount it does not state.
std::optional<int64_t> aarch64StackBytes(const BinaryImage &Image, va_t Begin,
                                         va_t FrameSet, va_t End);

} // namespace neverd

#endif // NEVERD_LIB_LOADER_AARCH64_PROLOGUESTACK_H
