//===- LinuxBootCompression.h - Kernel payload codecs ---------*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// Bounded decoding for streams used by the Linux boot protocols.
//===----------------------------------------------------------------------===//

#ifndef NEVERD_LIB_LOADER_LINUXBOOTCOMPRESSION_H
#define NEVERD_LIB_LOADER_LINUXBOOTCOMPRESSION_H

#include "neverd/support/LoadProgress.h"

#include "llvm/ADT/ArrayRef.h"
#include "llvm/Support/Error.h"

#include <cstdint>
#include <vector>

namespace neverd::linux_boot {

enum class Codec { None, Gzip, Bzip2, LegacyLZ4, Zstd, XZ, LZMA, LZ4Frame };
bool hasModuleHeader(llvm::ArrayRef<uint8_t> Bytes);
Codec codec(llvm::ArrayRef<uint8_t> Bytes);
const char *codecName(Codec Compression);
bool hasCompressedImageHeader(llvm::ArrayRef<uint8_t> Bytes);
/// Read the single gzip member between the IKCONFIG markers. The caller
/// checks the end marker immediately following the consumed member.
llvm::Expected<std::vector<uint8_t>>
expandKernelConfig(llvm::ArrayRef<uint8_t> Input, size_t &Consumed);
/// For gzip and LZ4, MemberSize leaves validation of any suffix to the
/// caller. Otherwise the decoder must consume the entire payload.
llvm::Expected<std::vector<uint8_t>> expand(llvm::ArrayRef<uint8_t> Bytes,
                                            Codec Compression, bool KbuildSize,
                                            const LoadProgress &Progress,
                                            size_t *MemberSize = nullptr);

} // namespace neverd::linux_boot

#endif // NEVERD_LIB_LOADER_LINUXBOOTCOMPRESSION_H
