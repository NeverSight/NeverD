//===- ScriptCode.h - Object-bound document tools --------------*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// A document can be read without a native image or a virtual address.
//===----------------------------------------------------------------------===//

#ifndef NEVERD_TOOLS_WORKER_SCRIPTCODE_H
#define NEVERD_TOOLS_WORKER_SCRIPTCODE_H

#include "common/binary/Backend.h"

namespace neverd::worker {

class Engine;

/// Add only the readers for this identified input. An attached native
/// workbench never grants file access by advertising its path.
std::unique_ptr<binary_tools::Backend>
openToolInput(Engine &engine, const std::string &path,
              const std::string &sha256, const std::string &attachment,
              transport::Json &metadata);

} // namespace neverd::worker

#endif // NEVERD_TOOLS_WORKER_SCRIPTCODE_H
