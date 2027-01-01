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

#include <map>
#include <mutex>
#include <optional>

namespace neverd {
struct BinaryImage;
}

namespace neverd::fast {

/// Project only fixed, unpatched Linux declarations with scalar register
/// carriers. The ordinary body checks still apply to the resulting facts.
void addLinuxKernelPrototypes(const BinaryImage &Image, StatedFunctions &Out,
                              bool IncludeScalars);

/// A bounded read may visit only a handful of the declarations in a
/// kernel. Project their arguments on first use. Forwarders borrow the
/// declaration at the public address and have no declaration of their own.
class KernelViewPrototypes {
  struct Projection {
    StatedFunction Function;
    std::optional<CalleeFacts> Facts;
  };

  // Reader calls can overlap. Published nodes and their arguments stay
  // at stable addresses and are never updated after the first projection.
  mutable std::mutex Lock;
  mutable std::map<va_t, Projection> Entries;

public:
  const CalleeFacts *lookup(const BinaryImage &Image,
                            const RegisterModel &Registers, va_t Entry) const;
  bool declares(va_t Entry, const StatedFunction *Function) const;
};

/// The cells and stack words \p Function is passed its arguments in, or
/// nothing where one of them is in no place the convention's cells cover: the
/// function is then read from its code, whole. On success also records
/// widths and pointer declarations for the integer arguments in \p Facts.
std::optional<ArgumentShape> statedArguments(const RegisterModel &Registers,
                                             const StatedFunction &Function,
                                             ParameterFacts &Facts);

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
