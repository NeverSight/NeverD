//===- CxxNameStem.h - C identifiers of C++ names in words ------*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// The C identifier stem of a C++ name as Microsoft's compiler, linker and
/// debug information spell it: decorated, or in words where a function local
/// to its module has no symbol.
///
//===----------------------------------------------------------------------===//

#ifndef NEVERD_BACKEND_C_CXXNAMESTEM_H
#define NEVERD_BACKEND_C_CXXNAMESTEM_H

#include "llvm/ADT/StringRef.h"

#include <string>

namespace neverd {

/// The C identifier of a C++ name, and which member of its class it names.
struct CxxNameStem {
  /// May hold bytes C does not allow in an identifier, which
  /// canonicalizeCProjectionIdentifier reads as word separators.
  std::string Text;
  /// What decorates the member in Microsoft's link names, where it is one of
  /// the members MsvcCallees.def describes by that: a constructor, a
  /// destructor, operator= or a conversion operator.  Zero for all others.
  char Member = '\0';
};

/// The scopes and the name of \p Name, which Microsoft decorated or which is
/// in words, joined by `_` without template arguments, parameters and unnamed
/// namespaces:
///
///   std::vector<int>::size                    std_vector_size
///   Shop::Shop, Shop::~Shop                   Shop_ctor, Shop_dtor
///   Shop::operator==                          Shop_equal
///   Shop<int>::`scalar deleting destructor'   Shop_scalar_deleting_destructor
///   Shop::`vftable'{for `Base'}               Shop_vftable_for_Base
///   `sell'::`2'::<lambda_1>::operator()       sell_2_lambda_1_call
///
/// Empty for a decorated name that does not demangle, one in words that has no
/// scope and names neither an operator nor what the compiler makes, and all
/// other names.
CxxNameStem cxxNameStem(llvm::StringRef Name);

} // namespace neverd

#endif // NEVERD_BACKEND_C_CXXNAMESTEM_H
