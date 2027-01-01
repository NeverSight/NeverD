//===- BytecodeRecovery.h - External-profile source recovery ----*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
#ifndef NEVERD_PIPELINE_BYTECODERECOVERY_H
#define NEVERD_PIPELINE_BYTECODERECOVERY_H

#include "neverd/analysis/BytecodeDecoder.h"
#include "neverd/pipeline/Limits.h"

#include "llvm/ADT/ArrayRef.h"
#include "llvm/ADT/StringRef.h"
#include "llvm/Support/Error.h"

#include <cstdint>
#include <string>
#include <vector>

namespace neverd {

struct CSourceMap;

/// Optional session output. These are the original bytecode blocks, not the
/// synthetic state-ABI blocks used only during emission. No native instruction
/// boundary or host ISA is inferred. Read only after successful recovery.
struct BytecodePresentation {
  std::vector<LowFunc> Functions;
  CSourceMap *SourceMap = nullptr;
};

/// Reachable bytecode blocks, before state-ABI scaffolding is introduced.
struct BytecodeBlockInfo {
  va_t Function;
  va_t Start;
  va_t End;
  std::vector<va_t> Successors;
};

struct BytecodeRecoveryResult {
  uint64_t Functions = 0;
  uint64_t Blocks = 0;
  uint64_t DecodedBytes = 0;
  uint64_t DecodedInstructions = 0;
  bool CheckedOnly = false;
  std::string Source;
  bool WithContext = false;
  uint64_t MappedObservations = 0;
  uint64_t UnmappedObservations = 0;
  uint64_t ReconstructedCalls = 0;
  uint64_t GuardedContractCalls = 0;
  uint64_t UnresolvedContractCalls = 0;
  bool Pseudocode = false;
  std::vector<BytecodeBlockInfo> CFG;
};

/// Recover externally specified bytecode using JSON request schema version 1.
/// The CLI and both plugin SDKs share this validation and source pipeline.
/// Coverage counts reachable instruction bytes, not authenticated native code.
/// Emission uses the explicit state ABI; it does not infer original C types,
/// run the input, or establish equivalence to an interpreter.
llvm::Expected<BytecodeRecoveryResult>
recoverBytecode(llvm::ArrayRef<uint8_t> Code, llvm::StringRef RequestJSON);

/// Dynamic decoder variant: request uses layout instead of profile. The
/// supplied callback selects instructions; all CFG/state/C rules remain shared.
llvm::Expected<BytecodeRecoveryResult>
recoverBytecode(llvm::ArrayRef<uint8_t> Code, llvm::StringRef RequestJSON,
                analysis::BytecodeDecodeCallback Decode,
                BytecodePresentation *Presentation = nullptr);
} // namespace neverd
#endif
