//===- X86DivideError.h - The processor's divide error in C ----*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// The helper both C views call where a checked division cannot complete.
//===----------------------------------------------------------------------===//

#ifndef NEVERD_LIB_BACKEND_C_RENDER_X86_X86DIVIDEERROR_H
#define NEVERD_LIB_BACKEND_C_RENDER_X86_X86DIVIDEERROR_H

#include "neverd/Common.h"

#include "llvm/Support/raw_ostream.h"

namespace neverd {

inline constexpr char X86DivideErrorCHelper[] = "neverd_divide_error";

/// Defines \p Name(divisor), which does not return. It stays a call: LLVM
/// cannot keep the pointer to a realigned frame over inline assembly in a
/// function that hands the frame to its handlers.
inline void writeX86DivideErrorCHelper(llvm::raw_ostream &OS,
                                       llvm::StringRef Name, Arch Target) {
  const bool Is64 = Target == Arch::X64;
  OS << "/* The processor's divide error, as the division itself raises it:\n"
        "   the handler gets STATUS_INTEGER_DIVIDE_BY_ZERO for a zero "
        "divisor,\n"
        "   else STATUS_INTEGER_OVERFLOW. */\n"
        "static __inline__ __attribute__((__noinline__, __noreturn__))\n"
        "void "
     << Name << "(" << (Is64 ? "uint64_t" : "uint32_t") << " divisor) {\n"
     << "    __asm__ __volatile__(\"" << (Is64 ? "divq" : "divl")
     << " %0\" : : \"r\"(divisor), \"a\"("
     << (Is64 ? "UINT64_MAX), \"d\"(UINT64_MAX)"
              : "UINT32_MAX), \"d\"(UINT32_MAX)")
     << " : \"cc\");\n"
        "    __builtin_unreachable();\n}\n\n";
}

} // namespace neverd

#endif // NEVERD_LIB_BACKEND_C_RENDER_X86_X86DIVIDEERROR_H
