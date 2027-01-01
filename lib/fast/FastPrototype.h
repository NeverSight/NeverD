//===- FastPrototype.h - Stated arguments as cells ------------*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// Reads what is stated of a function (neverd/fast/FastPrototype.h) in the
/// terms the route describes a callee in.
///
//===----------------------------------------------------------------------===//

#ifndef NEVERD_LIB_FAST_FASTPROTOTYPE_H
#define NEVERD_LIB_FAST_FASTPROTOTYPE_H

#include "FastRegisters.h"
#include "FastSummary.h"

#include "neverd/fast/FastPrototype.h"

#include <optional>

namespace neverd::fast {

/// The cells and stack words \p Function is passed its arguments in, or
/// nothing where one of them is in no place the convention's cells cover: the
/// function is then read from its code, whole.
std::optional<ArgumentShape> statedArguments(const RegisterModel &Registers,
                                             const StatedFunction &Function);

/// Byte offset of a stated stack argument within its word. Use the same
/// position for the heading and a load at a call site.
unsigned statedStackInset(const RegisterModel &Registers,
                          const StatedFunction &Function, unsigned K,
                          unsigned Bytes);

/// Place an imported C prototype whose parameters need more than the
/// catalog's counts. Retain the grouping of integer register pairs.
std::optional<ArgumentShape>
typedImportArguments(const BinaryImage &Image, const RegisterModel &Registers,
                     llvm::StringRef Name);

/// Whether the linked import at \p Slot has a scalar declaration without
/// a result. The name the call uses must agree with the original binding.
bool typedVoidImport(const BinaryImage &Image, va_t Slot, llvm::StringRef Name);

/// A nonzero high part of the MIPS PIC displacement from \p Entry, before
/// adding the function's own address and the signed low half.
bool isGlobalPointerHigh(const BinaryImage &Image, va_t Entry, uint64_t Value);

/// What the callers of \p Function go by, or nothing where
/// statedArguments() gives nothing. The facts refer to \p Function.
std::optional<CalleeFacts> statedFacts(const RegisterModel &Registers,
                                       const StatedFunction &Function);

/// Whether a function whose body reads the integer argument registers at the
/// positions of \p IntegerReads, and the argument registers \p Reads counts,
/// reads one \p Known does not have it passed: the prototype is then not the
/// one its code was made from.
bool readsUnstated(const RegisterModel &Registers, const CalleeFacts &Known,
                   uint8_t IntegerReads, const ArgumentShape &Reads);

} // namespace neverd::fast

#endif // NEVERD_LIB_FAST_FASTPROTOTYPE_H
