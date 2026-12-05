//===- FastBytecode.h - VM settings for fast pseudocode ---------*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// VM dialect and runtime settings used when rendering fast pseudocode.
//===----------------------------------------------------------------------===//

#ifndef NEVERD_FAST_FASTBYTECODE_H
#define NEVERD_FAST_FASTBYTECODE_H

#include "neverd/evm/analysis/EVMAnalyzer.h"
#include "neverd/fast/FastDecompile.h"
#include "neverd/sbf/analysis/SBFAnalyzer.h"

namespace neverd::fast {

struct FastBytecodeOptions {
  evm::AnalyzeOptions EVM;
  sbf::AnalyzeOptions SBF;
};

/// Render with the VM dialect and runtime selected by the caller.
llvm::Error
fastDecompile(const BinaryImage &Image,
              llvm::ArrayRef<std::pair<va_t, std::string>> Functions,
              llvm::raw_ostream &OS, FastDecompileStats *Stats,
              const FastBytecodeOptions *Options);

llvm::Error
fastDecompileFunctions(const BinaryImage &Image,
                       llvm::ArrayRef<std::pair<va_t, std::string>> Functions,
                       FastDecompileOutput &Output, FastDecompileStats *Stats,
                       const FastBytecodeOptions *Options);

llvm::Error
fastDecompileFunction(const BinaryImage &Image,
                      llvm::ArrayRef<std::pair<va_t, std::string>> Functions,
                      va_t Entry, FastDecompileOutput &Output,
                      FastDecompileStats *Stats,
                      const FastBytecodeOptions *Options);

} // namespace neverd::fast

#endif // NEVERD_FAST_FASTBYTECODE_H
