//===- I386Regparm.h - C register prefix for i386 words -------*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
#ifndef NEVERD_LIB_BACKEND_C_RENDER_X86_I386REGPARM_H
#define NEVERD_LIB_BACKEND_C_RENDER_X86_I386REGPARM_H

#include "llvm/ADT/StringRef.h"

#include <stdexcept>

namespace neverd {

// fastcall passes the first word in ECX. With exactly one word there
// are no stack arguments for the callee to pop.
inline constexpr llvm::StringLiteral I386ECXConvention =
    "__attribute__((fastcall)) ";

inline llvm::StringRef i386RegparmAttribute(unsigned Prefix) {
  switch (Prefix) {
  case 0:
    return "__attribute__((regparm(0))) ";
  case 1:
    return "__attribute__((regparm(1))) ";
  case 2:
    return "__attribute__((regparm(2))) ";
  default:
    throw std::invalid_argument("Invalid shortened i386 register prefix");
  }
}

inline llvm::StringRef i386RegparmAttribute(llvm::StringRef Value,
                                            unsigned Parameters) {
  unsigned Prefix;
  if (Value.getAsInteger(10, Prefix) || Prefix >= Parameters)
    throw std::invalid_argument("Invalid i386 register/stack boundary");
  return i386RegparmAttribute(Prefix);
}

} // namespace neverd

#endif // NEVERD_LIB_BACKEND_C_RENDER_X86_I386REGPARM_H
