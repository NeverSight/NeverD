//===- SBFRegisterTrace.h - LiteSVM execution witnesses ---------*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//

#ifndef NEVERD_TOOLS_SBF_CORPUS_REGISTERTRACE_H
#define NEVERD_TOOLS_SBF_CORPUS_REGISTERTRACE_H

#include "llvm/ADT/ArrayRef.h"
#include "llvm/ADT/StringRef.h"
#include "llvm/Support/JSON.h"

#include <cstdint>
#include <filesystem>

namespace neverd::sbf {
struct SBFProgram;

/// Compare a captured little-endian LiteSVM register trace with verified LowIR.
/// Check consecutive PCs from the loader entry, including matched guest
/// returns. Each observed target needs both its CALLX row and its successor
/// row.
llvm::Expected<llvm::json::Object>
checkRegisterTrace(const SBFProgram &Program, llvm::ArrayRef<uint8_t> ELF,
                   std::filesystem::path Registers, llvm::StringRef ProgramID,
                   uint64_t ByteBudget);
} // namespace neverd::sbf

#endif // NEVERD_TOOLS_SBF_CORPUS_REGISTERTRACE_H
