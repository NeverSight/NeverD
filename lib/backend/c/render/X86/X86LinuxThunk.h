//===- X86LinuxThunk.h - C convention for Linux thunks -------*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// Common C spelling for a verified x86 scheduler trampoline.
//===----------------------------------------------------------------------===//

#ifndef NEVERD_LIB_BACKEND_C_RENDER_X86_X86LINUXTHUNK_H
#define NEVERD_LIB_BACKEND_C_RENDER_X86_X86LINUXTHUNK_H

#include "llvm/ADT/StringRef.h"

namespace neverd {
// With just no_caller_saved_registers, Clang can pop the saved registers
// before a sibling jump, leaving the scheduler free to overwrite them.
inline constexpr llvm::StringLiteral X86LinuxPreemptConvention =
    "__attribute__((no_caller_saved_registers, disable_tail_calls)) ";
} // namespace neverd

#endif // NEVERD_LIB_BACKEND_C_RENDER_X86_X86LINUXTHUNK_H
