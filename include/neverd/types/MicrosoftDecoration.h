//===- MicrosoftDecoration.h - Types a decorated name states --*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// A Microsoft C++ decorated name spells its function's whole type: return,
/// parameters, convention and class.  The linker matches the type with the
/// name, so a definition or import of the name has that type.
///
//===----------------------------------------------------------------------===//

#ifndef NEVERD_TYPES_MICROSOFTDECORATION_H
#define NEVERD_TYPES_MICROSOFTDECORATION_H

#include "neverd/types/LocalTypes.h"

#include "llvm/ADT/StringRef.h"

#include <optional>

namespace neverd::types {

/// The function type the Microsoft C++ decorated name \p Name states, with
/// pointers of \p PointerBytes: its return and parameters as written, `this`
/// first for a member function, and its convention.  None where the name
/// states no ordinary function (a constructor, destructor or this-adjusting
/// thunk), or a convention or type C does not write the same way: a member
/// pointer, an array, a record a member function returns by value, or one
/// of C++'s own kinds of type.  A pointer to a type C cannot write points to
/// void; what a record or enumeration holds comes from the library the
/// result is read against, which leaves out a signature that passes one it
/// does not hold.
std::optional<FunctionDef> microsoftDecoratedFunction(llvm::StringRef Name,
                                                      unsigned PointerBytes);

} // namespace neverd::types

#endif // NEVERD_TYPES_MICROSOFTDECORATION_H
