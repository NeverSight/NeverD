//===- FastImageBytes.h - Bytes an image never changes ----------*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// The bytes of an image that stay what the file gives them. The loader's
/// reads of immutable memory do not take every machine; where they do not,
/// the fast route reads such bytes itself.
///
//===----------------------------------------------------------------------===//

#ifndef NEVERD_LIB_FAST_FASTIMAGEBYTES_H
#define NEVERD_LIB_FAST_FASTIMAGEBYTES_H

#include "neverd/Common.h"

#include "llvm/ADT/ArrayRef.h"

#include <cstdint>
#include <optional>
#include <vector>

namespace neverd {

struct BinaryImage;

namespace fast {

/// Every address the loader writes at when it relocates \p Image,
/// ascending.
std::vector<va_t> relocatedAddresses(const BinaryImage &Image);

/// The \p Bytes at \p At of \p Image, no more than eight, as the file gives
/// them: they lie in a segment that is never writable, and the loader
/// writes nothing over them when it relocates the image. \p RelocatedAt
/// holds every address it writes at, ascending. With \p AmongCode set the
/// segment must also be executable, as the constants are that a compiler
/// keeps among the instructions that read them. With \p Writable set the
/// segment may be writable: the caller knows that nothing but the loader
/// writes there. Nothing where that does not hold.
std::optional<uint64_t> unrelocatedBytes(const BinaryImage &Image,
                                         llvm::ArrayRef<va_t> RelocatedAt,
                                         va_t At, unsigned Bytes,
                                         bool AmongCode = false,
                                         bool Writable = false);

} // namespace fast
} // namespace neverd

#endif // NEVERD_LIB_FAST_FASTIMAGEBYTES_H
