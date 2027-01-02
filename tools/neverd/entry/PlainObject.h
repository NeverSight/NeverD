//===- PlainObject.h - Plain artifact queries ---------------*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//

#ifndef NEVERD_TOOLS_ENTRY_PLAINOBJECT_H
#define NEVERD_TOOLS_ENTRY_PLAINOBJECT_H

#include <optional>

namespace neverd::cli {

bool isObjectDump(int Argc, char *const Argv[]);

/// A disengaged result asks the full CLI to handle these arguments.
std::optional<int> runPlainObject(int Argc, char *Argv[]);

} // namespace neverd::cli

#endif // NEVERD_TOOLS_ENTRY_PLAINOBJECT_H
