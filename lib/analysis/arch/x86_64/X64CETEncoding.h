//===- X64CETEncoding.h - Original x64 ENDBR encoding ------------*- C++
//-*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// Shared instruction authentication for the IBT tracker and paged source.
//===----------------------------------------------------------------------===//

#ifndef NEVERD_LIB_ANALYSIS_ARCH_X86_64_X64CETENCODING_H
#define NEVERD_LIB_ANALYSIS_ARCH_X86_64_X64CETENCODING_H

#include "neverd/support/ISAEncoding.h"

#include "llvm/ADT/ArrayRef.h"
#include "llvm/Support/Endian.h"

namespace neverd::analysis::detail {
inline bool x64EndBranch(llvm::ArrayRef<uint8_t> Bytes) {
  return Bytes.size() == 4 &&
         llvm::support::endian::read32le(Bytes.data()) == x86::kEndbr64Word;
}
} // namespace neverd::analysis::detail

#endif // NEVERD_LIB_ANALYSIS_ARCH_X86_64_X64CETENCODING_H
