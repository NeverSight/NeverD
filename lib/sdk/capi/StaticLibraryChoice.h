//===- StaticLibraryChoice.h - The member a CLI function names --*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// Internal bridge for the CLI: the member of a static library that defines
/// the function a command names, so that the command reads that member of a
/// library of several objects.
//===----------------------------------------------------------------------===//

#ifndef NEVERD_LIB_SDK_CAPI_STATICLIBRARYCHOICE_H
#define NEVERD_LIB_SDK_CAPI_STATICLIBRARYCHOICE_H

#include "neverd/sdk/NeverDCAPITypes.h"

#include <string>

namespace neverd::sdk {

/// The key a load names the member of the static library at \p Path by, of
/// the member whose definition of \p Function the library's symbol table
/// names, when the library holds more than one object file; empty for a file
/// that is no such library, and when the table names no member for it.
NEVERD_API std::string staticLibraryMemberDefining(const char *Path,
                                                   const char *Function);

} // namespace neverd::sdk

#endif // NEVERD_LIB_SDK_CAPI_STATICLIBRARYCHOICE_H
