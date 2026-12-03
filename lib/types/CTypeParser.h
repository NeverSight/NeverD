//===- CTypeParser.h - Read a bundled C header ------------------*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// Internal entry point for building an unpublished system type library.
///
//===----------------------------------------------------------------------===//

#ifndef NEVERD_LIB_TYPES_CTYPEPARSER_H
#define NEVERD_LIB_TYPES_CTYPEPARSER_H

#include "neverd/types/TypeParse.h"

#include <optional>

namespace neverd::types {

/// Reads into a fresh private library. The caller discards it on error, so
/// the parser need not retain replaced definitions or report declaration names.
std::optional<SourceProblem> readFreshHeader(llvm::StringRef Source,
                                             TypeLibrary &Library);

} // namespace neverd::types

#endif // NEVERD_LIB_TYPES_CTYPEPARSER_H
