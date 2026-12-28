//===- AppleCompression.h - Apple's compression formats -----*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// The compression formats Apple's firmware and file systems keep their
/// payloads in, decoded: an LZFSE stream (its blocks of LZFSE with
/// compressed or plain tables, of LZVN and of raw bytes, to its end
/// marker), an LZVN stream alone, and the LZSS of a kernel cache's
/// "complzss" payload. Each decoder reads its input within its bounds,
/// writes at most the bytes its caller allows, and fails with the reason
/// on a stream that is malformed, truncated or decodes to other than it
/// says.
///
//===----------------------------------------------------------------------===//

#ifndef NEVERD_SUPPORT_APPLECOMPRESSION_H
#define NEVERD_SUPPORT_APPLECOMPRESSION_H

#include "llvm/ADT/ArrayRef.h"
#include "llvm/Support/Error.h"

#include <cstdint>
#include <vector>

namespace neverd::compression {

/// Whether \p Bytes start an LZFSE stream: a block magic "bvx2", "bvx1",
/// "bvxn", "bvx-" or "bvx$".
bool isLZFSE(llvm::ArrayRef<uint8_t> Bytes);

/// The bytes the LZFSE stream \p Bytes decodes to, at most \p MaxOut of
/// them. The stream ends at its end marker; the bytes past it are returned
/// in \p Rest when it is not null, and are an error otherwise.
llvm::Expected<std::vector<uint8_t>>
decodeLZFSE(llvm::ArrayRef<uint8_t> Bytes, uint64_t MaxOut,
            llvm::ArrayRef<uint8_t> *Rest = nullptr);

/// The \p RawBytes bytes the LZVN stream \p Bytes decodes to, the stream
/// ending in its end-of-stream opcode at its last byte.
llvm::Expected<std::vector<uint8_t>> decodeLZVN(llvm::ArrayRef<uint8_t> Bytes,
                                                uint64_t RawBytes);

/// The \p RawBytes bytes Apple's LZSS stream \p Bytes decodes to: a ring of
/// 4096 bytes that starts with 4078 spaces, a flag byte for each eight
/// items, a literal or a position and length of 3 to 18 bytes in the ring.
llvm::Expected<std::vector<uint8_t>> decodeLZSS(llvm::ArrayRef<uint8_t> Bytes,
                                                uint64_t RawBytes);

/// The Adler-32 checksum of \p Bytes, as a "complzss" header and the end of
/// a zlib stream give it, or of them after the bytes \p Sum is the one of.
uint32_t adler32(llvm::ArrayRef<uint8_t> Bytes, uint32_t Sum = 1);

} // namespace neverd::compression

#endif // NEVERD_SUPPORT_APPLECOMPRESSION_H
