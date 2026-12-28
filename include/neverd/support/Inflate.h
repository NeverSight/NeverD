//===- Inflate.h - Expand a zlib stream of known size -----------*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// Expands a whole zlib stream (RFC 1950 and 1951) in one call, into room of
/// exactly the size it expands to, as the headers of compressed debug
/// sections state it. It takes and refuses the same streams as zlib's
/// uncompress(), in a third of the time.
///
//===----------------------------------------------------------------------===//

#ifndef NEVERD_SUPPORT_INFLATE_H
#define NEVERD_SUPPORT_INFLATE_H

#include "llvm/ADT/ArrayRef.h"

#include <cstdint>

namespace neverd::compression {

/// Expands the zlib stream at the start of \p Stream into \p Out. False when
/// it is malformed or cut short, does not expand to the size of \p Out, or
/// its checksum does not match; \p Out then holds nothing of use. Bytes
/// after the end of the stream are left alone.
bool inflateZlib(llvm::ArrayRef<uint8_t> Stream,
                 llvm::MutableArrayRef<uint8_t> Out);

} // namespace neverd::compression

#endif // NEVERD_SUPPORT_INFLATE_H
