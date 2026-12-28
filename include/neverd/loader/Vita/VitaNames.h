//===- VitaNames.h - Names of PlayStation Vita libraries --------*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// Names for what modules of the PlayStation Vita export and import. The
/// modules have only a number (NID) for each symbol of a library, made from
/// its name by a hash. Public headers list the names of the system's
/// libraries.
//===----------------------------------------------------------------------===//

#ifndef NEVERD_LOADER_VITA_VITANAMES_H
#define NEVERD_LOADER_VITA_VITANAMES_H

#include "neverd/loader/Vita/VitaModule.h"

#include "llvm/ADT/StringRef.h"

#include <string>

namespace neverd::vita {

/// The name of \p Symbol of library \p Of, or nothing where no public header
/// gives one, or gives two.
llvm::StringRef publishedName(const Library &Of, const LibrarySymbol &Symbol);

/// What an image calls \p Symbol of \p Of: its published name, or the name of
/// the library and the number.
std::string symbolName(const Library &Of, const LibrarySymbol &Symbol);

} // namespace neverd::vita

#endif // NEVERD_LOADER_VITA_VITANAMES_H
