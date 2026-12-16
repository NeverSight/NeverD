//===- CILNames.h - The names CIL tokens refer to ---------------*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// Name what a CIL token refers to (a type, a method, a field, a generic
/// instance or a user string) as C# readers know it, and list a method's
/// instructions with those names.
//===----------------------------------------------------------------------===//

#ifndef NEVERD_LOADER_CIL_CILNAMES_H
#define NEVERD_LOADER_CIL_CILNAMES_H

#include "neverd/loader/CIL/CILCode.h"
#include "neverd/loader/CIL/CILMetadata.h"

#include <cstdint>
#include <optional>
#include <string>

namespace neverd::cil {

/// The TypeDef row whose method or field list holds row \p Row of
/// \p Of (MethodDef or Field), or none.
std::optional<uint32_t> owningType(const Metadata &M, Table Of, uint32_t Row);

/// The name \p Token refers to: `Namespace.Type`, `Namespace.Type::Member`,
/// `Type::Method<Args>`, or a user string as a C# literal. A token that
/// names no row names itself (`token 0x0A0000FF`).
std::string tokenName(const Metadata &M, uint32_t Token);

/// A C# string literal of \p Text.
std::string stringLiteral(llvm::StringRef Text);

/// The method's signature as C# declares it, with its declaring type.
std::string methodDeclaration(const Metadata &M, uint32_t Method);

/// The method's instructions, one a line: `IL_0010: call Type::Method`.
std::string listMethod(const Metadata &M, const MethodCode &Code);

} // namespace neverd::cil

#endif // NEVERD_LOADER_CIL_CILNAMES_H
