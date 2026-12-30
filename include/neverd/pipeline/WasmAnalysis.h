//===- WasmAnalysis.h - WebAssembly call and value evidence -----*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// Inspect validated WebAssembly instructions before lowering to the carrier
/// ABI. All indices include imports. A direct edge is a possible call site,
/// never a prediction about a table or about which branch executes.
//===----------------------------------------------------------------------===//

#ifndef NEVERD_PIPELINE_WASMANALYSIS_H
#define NEVERD_PIPELINE_WASMANALYSIS_H

#include "neverd/loader/Wasm/WasmCode.h"

#include "llvm/ADT/ArrayRef.h"
#include "llvm/ADT/STLFunctionalExtras.h"
#include "llvm/ADT/StringRef.h"
#include "llvm/Support/Error.h"

#include <cstdint>
#include <optional>
#include <string>

namespace neverd::wasm {

struct AnalysisCoverage {
  unsigned Bodies = 0, Skipped = 0, FirstSkipped = 0;
  std::string Diagnostic;
  uint64_t Indirect = 0, DepthLimited = 0;
};

struct DirectCall {
  uint32_t Caller, Callee;
  uint64_t Offset;
};

struct CallSearch {
  AnalysisCoverage Coverage;
  bool Found = false;
};

/// Without Target, stream all callers of Source. With Target, stream one
/// shortest known direct path from Source (zero edges for Source == Target).
llvm::Expected<CallSearch>
searchCalls(const Module &M, llvm::ArrayRef<uint8_t> File, uint32_t Source,
            std::optional<uint32_t> Target, unsigned MaxDepth,
            llvm::function_ref<void(DirectCall)> Emit,
            llvm::function_ref<bool()> Cancelled);

} // namespace neverd::wasm

#endif // NEVERD_PIPELINE_WASMANALYSIS_H
