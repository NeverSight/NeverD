//===- X64GeneralRegisters.h - C without vector registers -------*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// A call that keeps no register, as the hold of a `__try` is
/// (COFFSEHHolds.h), makes a Win64 function save XMM6 to XMM15 for its
/// caller: 160 bytes of its frame. Clang saves none of them in a function it
/// may use no vector register in at all.
//===----------------------------------------------------------------------===//

#ifndef NEVERD_LIB_BACKEND_C_X86_X64GENERALREGISTERS_H
#define NEVERD_LIB_BACKEND_C_X86_X64GENERALREGISTERS_H

#include "../dialect/CSyntax.h"

#include "llvm/ADT/ArrayRef.h"
#include "llvm/ADT/STLFunctionalExtras.h"
#include "llvm/ADT/StringRef.h"

namespace neverd::c_stub {

/// Whether Clang compiles the definition that \p Tokens are of, which end
/// with an End token, for general registers alone. What the text does not
/// tell for certain answers no: Clang refuses some of its own intrinsics
/// there. \p IsRoutine tells the names the unit declares as functions.
bool fitsGeneralRegisters(llvm::ArrayRef<csyntax::Token> Tokens,
                          llvm::function_ref<bool(llvm::StringRef)> IsRoutine);

} // namespace neverd::c_stub

#endif // NEVERD_LIB_BACKEND_C_X86_X64GENERALREGISTERS_H
