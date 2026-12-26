//===- ProcedureSignature.h - What procedures take and return -*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// What debug information states of every procedure of a program as a caller
/// needs it: the types it takes and returns, with what the Microsoft C++
/// compilers pass beyond its declaration. A type says its class and its size
/// and nothing else, so many procedures share one signature and a program's
/// tens of thousands are read at once. FunctionSym describes one function,
/// its names and whole types included.
///
//===----------------------------------------------------------------------===//

#ifndef NEVERD_DEBUG_PROCEDURESIGNATURE_H
#define NEVERD_DEBUG_PROCEDURESIGNATURE_H

#include "neverd/Common.h"
#include "neverd/debug/DebugContext.h"
#include "neverd/ir/NdTypes.h"

#include <cstddef>
#include <cstdint>
#include <optional>
#include <utility>
#include <vector>

namespace neverd {

/// One signature, as its source declares it.
struct ProcedureSignature {
  /// void for a procedure that returns nothing. A record has no members and
  /// a pointer points to void; NdType::Passing says how a record passes.
  TypeRef Result;
  /// The declared parameters, without the object of an instance method.
  std::vector<TypeRef> Parameters;
  DebugCallConv Convention = DebugCallConv::Unknown;
  /// More arguments may follow the declared ones.
  bool Variadic = false;
  /// It is called on an object, whose address it takes first.
  bool InstanceMethod = false;
  /// Its caller passes the address of room for the result, though the
  /// record would fit a register.
  bool ResultByAddress = false;
  /// It constructs its object and, though declared to return nothing,
  /// returns the object's address.
  bool Constructor = false;
  /// A constructor of a class with virtual bases, which takes a last int
  /// that says whether it constructs those too.
  bool ConstructsVirtualBases = false;
};

/// What a procedure takes and returns in all, its declaration's parameters
/// and result among it: scalars and records a calling convention places
/// without knowing the rest.
struct CallSignature {
  TypeRef Result;
  std::vector<TypeRef> Parameters;
  /// Which parameter is the address of room for the result, where a
  /// parameter is.
  std::optional<size_t> ResultAddress;
};

/// \p Signature as the Microsoft C++ compilers for x64 compile it: the
/// object, the address of room for the result, the declared parameters, then
/// whether the virtual bases are to be constructed. A constructor and a
/// procedure given room for its result return that address.
CallSignature microsoftCallSignature(const ProcedureSignature &Signature);

/// The signatures of a program's procedures.
struct ProcedureSignatures {
  std::vector<ProcedureSignature> Distinct;
  /// Each entry with the index of a signature stated of a procedure there,
  /// by entry, each pair once. The linker gives identical procedures one
  /// entry, which then has every signature of theirs.
  std::vector<std::pair<va_t, uint32_t>> Procedures;
  /// Procedures left out: their records do not describe every type they take
  /// or return, or give a calling convention of a language's own.
  size_t Undescribed = 0;
};

} // namespace neverd

#endif // NEVERD_DEBUG_PROCEDURESIGNATURE_H
