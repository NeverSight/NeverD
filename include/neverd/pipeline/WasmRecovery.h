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
#include <functional>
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
  /// Whether the recovery read it (WasmRecoveryOptions); a function left
  /// unselected is named here, neither read nor refused.
  bool Selected = true;
  /// The size of its body in the file.
  uint64_t BodySize = 0;
};

struct WasmRecoveryOptions {
  /// The functions to read, by index in the module's function index space
  /// and by the C name the recovery gives them; with neither, every
  /// function the module defines.
  std::vector<uint32_t> Functions;
  std::vector<std::string> Named;
  /// False names the functions without reading any code: no C is written.
  bool ReadCode = true;
  /// Polled before each function and before the C is written: true stops
  /// the recovery, which then fails as cancelled.
  std::function<bool()> Cancelled;
  /// Project unambiguous linear-memory field evidence at individual
  /// HighIR uses. Leave the integer ABI of wasm32 addresses unchanged.
  bool InferFields = false;
};

struct WasmRecoveryResult {
  std::string Source;
  /// The functions the module defines, in index order.
  std::vector<WasmRecoveredFunction> Functions;
};

/// The C of the module \p Module holds. Fails for a module the reader
/// refuses, for a selected index or name the module defines no function
/// at, and when cancelled; a function it cannot read or lower is left out
/// of the C and named in the result.
llvm::Expected<WasmRecoveryResult>
recoverWasmSource(llvm::ArrayRef<uint8_t> Module,
                  const WasmRecoveryOptions &Options = {});

} // namespace neverd

#endif // NEVERD_PIPELINE_WASMRECOVERY_H
