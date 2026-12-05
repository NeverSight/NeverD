//===- FastBytecode.h - Fast VM pseudocode ----------------------*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// Render the selected VM entries with their instruction addresses.
//===----------------------------------------------------------------------===//

#ifndef NEVERD_LIB_FAST_FASTBYTECODE_H
#define NEVERD_LIB_FAST_FASTBYTECODE_H

#include "neverd/fast/FastDecompile.h"

#include <optional>

namespace neverd::fast {

struct FastBytecodeOptions;

llvm::Error
renderBytecode(const BinaryImage &Image,
               llvm::ArrayRef<std::pair<va_t, std::string>> Functions,
               std::optional<va_t> Only, const FastBytecodeOptions *Options,
               FastDecompileOutput &Output);

} // namespace neverd::fast

#endif // NEVERD_LIB_FAST_FASTBYTECODE_H
