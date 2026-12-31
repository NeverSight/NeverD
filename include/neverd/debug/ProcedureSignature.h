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
  /// It returns its object's address, though declared to return nothing: it
  /// is a constructor, or a destructor that may free the object.
  bool ReturnsObject = false;
  /// It takes an int its declaration does not list, the last argument, or the
  /// first after the object where more may follow the declared ones: whether
  /// a constructor constructs its class's virtual bases too, or whether a
  /// destructor frees the object.
  bool TakesFlag = false;
  /// Its compiler may have dropped parameters the code never reads, and does
  /// not say where each of these is. The others then pass where a shorter list
  /// puts them.
  bool MayLackParameters = false;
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
/// the flag that is not declared. A constructor and a procedure given room for
/// its result return that address.
CallSignature microsoftCallSignature(const ProcedureSignature &Signature);

/// \p Signature as DebugContext::resolveCallSignature gives it, for x64: a
/// record a register holds is the integer its bytes are, any other the
/// address of its caller's copy.  None for a procedure of another convention
/// and for a result in a vector register that is no float.
std::optional<FunctionSym>
microsoftCallScalars(const ProcedureSignature &Signature);

/// What a call of code shared by a function called as \p A and one called as
/// \p B passes, both of microsoftCallScalars, or with the types the source
/// names in place of its scalars.  Code that is the same for both reads no
/// argument only one of them is given, no more of another than either gives,
/// and returns all that either takes; it has a type only where both name that
/// one.  None where an argument both take or their results are of different
/// classes, or one alone is variadic.
std::optional<FunctionSym> callScalarsOfBoth(FunctionSym A,
                                             const FunctionSym &B);

/// The signatures of a program's procedures and of its calls through pointers.
struct ProcedureSignatures {
  std::vector<ProcedureSignature> Distinct;
  /// A place in the code that a procedure type is stated of.
  struct Place {
    va_t Address = 0;
    /// The index in Distinct of the type's signature.
    uint32_t Signature = 0;
    /// The type itself, by its index in the records.
    uint32_t Type = 0;

    auto operator<=>(const Place &) const = default;
  };
  /// The entries of the procedures, sorted, each with a type once. The linker
  /// gives identical procedures one entry, which then has every type of theirs.
  std::vector<Place> Procedures;
  /// The instructions of the calls through pointers, likewise, with the type
  /// of what each calls. A call in code that is the same for several
  /// procedures has what each of them states.
  std::vector<Place> CallSites;
  /// Procedures left out: their records do not describe every type they take
  /// or return, or give a calling convention of a language's own.
  size_t Undescribed = 0;
};

} // namespace neverd

#endif // NEVERD_DEBUG_PROCEDURESIGNATURE_H
