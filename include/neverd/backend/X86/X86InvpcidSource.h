//===- X86InvpcidSource.h - INVPCID's source spelling -----------*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// INVPCID as the LLVM emitter runs it and as C writes it: the source's
/// `_invpcid(type, descriptor)`, which both C routes print.
///
//===----------------------------------------------------------------------===//

#ifndef NEVERD_BACKEND_X86_X86INVPCIDSOURCE_H
#define NEVERD_BACKEND_X86_X86INVPCIDSOURCE_H

#include <string>

namespace neverd {

/// LLVM's inline assembly for INVPCID: the type register is $0 and the
/// descriptor's address $1, the operands of `_invpcid` in their order.
inline constexpr const char *X86InvpcidAssembly = "invpcid ($1), $0";

/// C's INVPCID, the source intrinsic `_invpcid(type, descriptor)`.
inline std::string x86InvpcidSource(const std::string &Type,
                                    const std::string &Descriptor) {
  return "_invpcid((unsigned int)(" + Type + "), (void *)(uintptr_t)(" +
         Descriptor + "))";
}

} // namespace neverd

#endif // NEVERD_BACKEND_X86_X86INVPCIDSOURCE_H
