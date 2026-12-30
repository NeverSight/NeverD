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
  uint64_t Indirect = 0, Imports = 0, Recursive = 0, DepthLimited = 0;
  unsigned SummariesBuilt = 0, SummaryHits = 0;
  bool WorkLimited = false;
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

/// A chain of definitions rooted at an input, a value producer or an
/// unknown. Arithmetic wraps at the opcode width. A memory displacement
/// stays on the access and is never folded into that arithmetic.
struct Origin {
  enum Kind {
    Parameter,
    Integer,
    Global,
    Load,
    Transform,
    CallResult,
    Computed,
    Truncated
  };
  Kind Source;
  uint32_t Function, Index;
  uint64_t Offset, Immediate;
  Opcode Code;
  const Origin *Base = nullptr;
  unsigned Steps = 0;
  // A scaled operand is independent evidence about an i32 address. It
  // does not establish an address root for the ordinary value chain.
  const Origin *Scale = nullptr;
  const Origin *Addend = nullptr;
  // Snapshot bounds at the arithmetic instruction. Later guards on a
  // reused local cannot retroactively constrain an earlier computation.
  uint32_t IndexMax = UINT32_MAX, BaseMax = UINT32_MAX;
};

struct IndexedAddress {
  const Origin *Base;
  const Origin *Index;
  uint32_t Stride;
  bool HasBase;
  bool MayWrap;
  uint32_t IndexMax, BaseMax;
  bool ScaleMayWrap;
};

/// Identify i32 base + index * stride before applying the non-wrapping
/// memory displacement. A lone scale has an implicit zero base.
std::optional<IndexedAddress> indexedAddress(const Origin *Address);

/// All references are valid for the duration of the callback only. Via
/// contains the absolute offsets of the calls leading to this activation.
struct FlowEvent {
  enum Kind { Call, Argument, Result, Return, Access, Operand };
  Kind What;
  uint32_t Function;
  const Instruction &Op;
  llvm::ArrayRef<uint64_t> Via;
  const Origin *Value = nullptr;
  uint32_t Index = 0;
  const Origin *Stored = nullptr;
  const Origin *Expected = nullptr;
  llvm::StringRef Resolution;
  /// Inclusive maximum for an indirect call's table operand.
  uint32_t SlotMax = UINT32_MAX;
  /// Upper bound of an argument, result or return, at this occurrence.
  uint32_t ValueMax = UINT32_MAX;
};

/// Track immutable value provenance per call site, without equating repeated
/// reads of mutable storage. The root must be a definition.
llvm::Expected<AnalysisCoverage>
traceValues(const Module &M, llvm::ArrayRef<uint8_t> File, uint32_t Root,
            unsigned MaxDepth, llvm::function_ref<void(const FlowEvent &)> Emit,
            llvm::function_ref<bool()> Cancelled, bool Reuse = true);

} // namespace neverd::wasm

#endif // NEVERD_PIPELINE_WASMANALYSIS_H
