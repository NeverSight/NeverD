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
// The selector is never called. Retain the executable section, object
// extent and every byte of padding without introducing a C prologue.
inline constexpr llvm::StringLiteral X86LinuxVerwObject =
    R"c(/* VERW operand: __KERNEL_DS, followed by INT3 padding. */
__asm__(".pushsection .entry.text,\"ax\",@progbits\n"
        ".balign 64\n.globl x86_verw_sel\n.type x86_verw_sel,@object\n"
        "x86_verw_sel: .short 0x18\n.fill 62,1,0xcc\n"
        ".size x86_verw_sel, .-x86_verw_sel\n.popsection");
)c";
} // namespace neverd

#endif // NEVERD_LIB_BACKEND_C_RENDER_X86_X86LINUXTHUNK_H
