//===- WebDocument.h - A single local Web source document ------*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// Read one explicitly selected source document, without running it or
/// opening referenced resources.
///
//===----------------------------------------------------------------------===//

#ifndef NEVERD_TOOLS_NEVERD_WORKER_WEBDOCUMENT_H
#define NEVERD_TOOLS_NEVERD_WORKER_WEBDOCUMENT_H

#include "Protocol.h"

#include <filesystem>
#include <functional>

namespace neverd::worker {

/// A language-recovery-v1 report with the unchanged UTF-8 source at root
/// and, when supported, exact source ranges from the offline Web engine.
Json webDocument(const std::filesystem::path &path,
                 const std::function<bool()> &cancelled = {});

} // namespace neverd::worker

#endif // NEVERD_TOOLS_NEVERD_WORKER_WEBDOCUMENT_H
