//===- CVariableName.h - C names of the program's variables --------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// Spells the names debug information gives variables as C, for both C views.
///
//===----------------------------------------------------------------------===//

#ifndef NEVERD_LIB_BACKEND_C_CVARIABLENAME_H
#define NEVERD_LIB_BACKEND_C_CVARIABLENAME_H

#include "CIdentifier.h"

#include "llvm/ADT/STLExtras.h"
#include "llvm/ADT/STLFunctionalExtras.h"
#include "llvm/ADT/StringRef.h"

#include <string>

namespace neverd {

/// Whether GNU C or a Windows compiler defines \p Name as a macro on some
/// target, which would replace a variable's name.
inline bool isPredefinedCMacro(llvm::StringRef Name) {
  static constexpr llvm::StringLiteral Macros[] = {
      "AVR",  "MIPSEB", "MIPSEL", "PPC",     "WIN32", "WIN64", "WINNT",
      "i386", "linux",  "mips",   "powerpc", "sparc", "sun",   "unix"};
  return llvm::is_contained(Macros, Name);
}

/// The C identifier of the variable \p Name: the name itself where C can spell
/// it. A variable has no decorated name, so one that looks like a symbol's
/// stays as it is.
inline std::string cVariableName(llvm::StringRef Name) {
  if (isPredefinedCMacro(Name))
    return (Name + "_").str();
  const bool Spelled = !Name.empty() && !llvm::isDigit(Name.front()) &&
                       llvm::all_of(Name.bytes(),
                                    [](unsigned char Ch) {
                                      return isCProjectionIdentifierByte(Ch);
                                    }) &&
                       !isCProjectionKeyword(Name);
  return Spelled ? Name.str() : canonicalizeCProjectionIdentifier(Name, "var");
}

/// \p Name, followed by `_` as often as it takes to be none of the names
/// \p IsTaken knows.
inline std::string
nameApartFrom(std::string Name,
              llvm::function_ref<bool(llvm::StringRef)> IsTaken) {
  while (IsTaken(Name))
    Name += '_';
  return Name;
}

} // namespace neverd

#endif // NEVERD_LIB_BACKEND_C_CVARIABLENAME_H
