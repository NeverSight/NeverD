//===- WasmRecovery.h - C of a WebAssembly module ---------------*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// Decompile the functions a WebAssembly module defines to C. Each function
/// is read and validated (loader/Wasm), lowered to carrier LowIR
/// (lift/Wasm), and goes through MedIR, HighIR and HighC as native code
/// does. Functions, imports and globals take the names the module gives
/// them; a function the lowering does not read is left out and named, not
/// guessed (WasmRecoveredFunction::Refusal).
//===----------------------------------------------------------------------===//

#ifndef NEVERD_PIPELINE_WASMRECOVERY_H
#define NEVERD_PIPELINE_WASMRECOVERY_H

#include "neverd/Common.h"

#include "llvm/ADT/ArrayRef.h"
#include "llvm/Support/Error.h"

#include <cstdint>
#include <string>
#include <vector>

namespace neverd {

struct WasmRecoveredFunction {
  /// Its index in the module's function index space, its C name, where its
  /// first instruction lies in the file, and the address the carrier gave
  /// it (the C's neverd.entry).
  uint32_t Index = 0;
  std::string Name;
  uint64_t CodeOffset = 0;
  va_t Entry = 0;
  /// Why it is not in the C, or empty.
  std::string Refusal;
};

struct WasmRecoveryResult {
  std::string Source;
  /// The functions the module defines, in index order.
  std::vector<WasmRecoveredFunction> Functions;
};

/// The C of the module \p Module holds. Fails for a module the reader
/// refuses; a function it cannot read or lower is left out of the C and
/// named in the result.
llvm::Expected<WasmRecoveryResult>
recoverWasmSource(llvm::ArrayRef<uint8_t> Module);

} // namespace neverd

#endif // NEVERD_PIPELINE_WASMRECOVERY_H
