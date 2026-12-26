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

/// Render with the VM dialect and runtime selected by the caller. For a
/// native processor \p Stated, where given, says what is known of functions
/// besides their code (FastPrototype.h).
llvm::Error
fastDecompile(const BinaryImage &Image,
              llvm::ArrayRef<std::pair<va_t, std::string>> Functions,
              llvm::raw_ostream &OS, FastDecompileStats *Stats,
              const FastBytecodeOptions *Options,
              const StatedFunctions *Stated = nullptr);

llvm::Error
fastDecompileFunctions(const BinaryImage &Image,
                       llvm::ArrayRef<std::pair<va_t, std::string>> Functions,
                       FastDecompileOutput &Output, FastDecompileStats *Stats,
                       const FastBytecodeOptions *Options,
                       const StatedFunctions *Stated = nullptr);

llvm::Error
fastDecompileFunction(const BinaryImage &Image,
                      llvm::ArrayRef<std::pair<va_t, std::string>> Functions,
                      va_t Entry, FastDecompileOutput &Output,
                      FastDecompileStats *Stats,
                      const FastBytecodeOptions *Options,
                      const StatedFunctions *Stated = nullptr);

} // namespace neverd::fast

#endif // NEVERD_FAST_FASTBYTECODE_H
