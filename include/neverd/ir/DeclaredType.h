//===- DeclaredType.h - Two readings of one declared type -------*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// Tells whether two type graphs are readings of the same declared C type, and
/// how large an object of a declared type is.
///
//===----------------------------------------------------------------------===//

#ifndef NEVERD_IR_DECLARED_TYPE_H
#define NEVERD_IR_DECLARED_TYPE_H

#include "neverd/ir/NdTypes.h"

#include <cstdint>
#include <optional>

namespace neverd {

/// Whether \p Left and \p Right declare one C type.  A reader of debug
/// information builds a new graph each time it reads a declaration, so which
/// object holds a type says nothing about it: the answer is the same however
/// often, and in whatever order, the declarations were read.
///
/// Types equalSourceTypes finds equal declare one type.  It describes values
/// a call passes, though, and refuses pointers of 32-bit targets and most of
/// what is only displayed, so here a pointer of any width also compares by
/// what it points to, and a named record by its name, its size and the places
/// of the members both readings have given it.  This answer says how C spells
/// a value, never how a call passes it.
bool sameDeclaredType(const TypeRef &Left, const TypeRef &Right);

/// The bytes an object declared with \p Type takes, an array's from its
/// element and its count.  None where the type states none, as an incomplete
/// one does not.
std::optional<uint64_t> declaredTypeSize(const TypeRef &Type);

} // namespace neverd

#endif // NEVERD_IR_DECLARED_TYPE_H
