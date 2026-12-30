//===- Win32RuntimeStorage.h - Linked Win32 runtime data -------*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// Storage required by the verified Win32 C runtime projections.
///
//===----------------------------------------------------------------------===//

#ifndef NEVERD_BACKEND_C_LLVMC_WIN32RUNTIMESTORAGE_H
#define NEVERD_BACKEND_C_LLVMC_WIN32RUNTIMESTORAGE_H

#include "neverd/Common.h"

namespace neverd {
struct BinaryImage;

namespace c_detail {

/// Whether the runtime at this entry can require an image-relative view of
/// contiguous storage even when the ordinary loads only name scalar fields.
bool needsWin32RuntimeStorage(const BinaryImage &Image, va_t Entry);

} // namespace c_detail
} // namespace neverd

#endif // NEVERD_BACKEND_C_LLVMC_WIN32RUNTIMESTORAGE_H
