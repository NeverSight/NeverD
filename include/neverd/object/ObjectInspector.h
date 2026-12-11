//===- ObjectInspector.h - On-disk artifact inspection ------*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
//
// \file
// Field and range queries shared by the CLI, SDK and workbench.
//
//===----------------------------------------------------------------------===//

#ifndef NEVERD_OBJECT_OBJECTINSPECTOR_H
#define NEVERD_OBJECT_OBJECTINSPECTOR_H

#include "llvm/ADT/STLFunctionalExtras.h"
#include "llvm/Support/JSON.h"

#include <filesystem>

namespace neverd::object {

using StopProbe = llvm::function_ref<bool()>;

/// Version 1 inspection, edit plan or capability request. Path can be empty
/// for capabilities. The result owns its strings, including diagnostics.
llvm::json::Object inspect(const std::filesystem::path &Path,
                           const llvm::json::Object &Request, StopProbe Stop);

} // namespace neverd::object

#endif // NEVERD_OBJECT_OBJECTINSPECTOR_H
