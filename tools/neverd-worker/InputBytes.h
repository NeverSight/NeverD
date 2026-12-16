//===- InputBytes.h - Byte ranges of an opened input file -------*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// Read a range of the original input file by file offset, as the worker's
/// file_bytes operation answers: for an image the engine loaded, and for a
/// file it could not load, whose bytes are all a reader has.
///
//===----------------------------------------------------------------------===//

#ifndef NEVERD_TOOLS_WORKER_INPUTBYTES_H
#define NEVERD_TOOLS_WORKER_INPUTBYTES_H

#include "Protocol.h"

#include <cstdint>
#include <filesystem>

namespace neverd::worker {

/// The bytes at {file_offset, size} of \p payload in the input at \p path,
/// which had \p openedSize bytes and was last written at \p openedTime when it
/// was opened.  A file that changed since then is refused as input_changed.
Json readInputBytes(const std::filesystem::path &path,
                    std::uintmax_t openedSize,
                    std::filesystem::file_time_type openedTime,
                    const Json &payload);

} // namespace neverd::worker

#endif // NEVERD_TOOLS_WORKER_INPUTBYTES_H
