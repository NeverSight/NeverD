//===- SBFRegisterTrace.h - LiteSVM execution witnesses ---------*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//

#ifndef NEVERD_TOOLS_SBF_CORPUS_REGISTERTRACE_H
#define NEVERD_TOOLS_SBF_CORPUS_REGISTERTRACE_H

#include "neverd/sbf/analysis/SBFDataflow.h"

#include "llvm/ADT/ArrayRef.h"
#include "llvm/ADT/StringRef.h"
#include "llvm/Support/JSON.h"

#include <cstdint>
#include <filesystem>

namespace neverd::sbf {
/// Read selected registers and the surviving, previously observed words at an
/// exact row. Requested words must lie entirely in scratch memory. Unobserved
/// words stay unknown. Consume Facts only after the whole trace passes
/// verification.
struct RegisterTraceOrigin {
  size_t Step;
  size_t Slot;
  llvm::ArrayRef<unsigned> Registers;
  llvm::ArrayRef<uint64_t> WordAddresses;
  MachineState Facts{};
};

/// Compare a captured little-endian LiteSVM register trace with verified LowIR.
/// Check consecutive PCs from the loader entry, including matched guest
/// returns. Each observed target needs both its CALLX row and its successor
/// row.
llvm::Expected<llvm::json::Object>
checkRegisterTrace(const SBFProgram &Program, llvm::ArrayRef<uint8_t> ELF,
                   std::filesystem::path Registers, llvm::StringRef ProgramID,
                   uint64_t ByteBudget, RegisterTraceOrigin *Origin = nullptr);
} // namespace neverd::sbf

#endif // NEVERD_TOOLS_SBF_CORPUS_REGISTERTRACE_H
