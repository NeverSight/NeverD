//===- EVMCEmitter.h - EVM to standalone C23 backend ----------*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// Declares emission of a checked C23 `_BitInt(256)` EVM state machine.
///
//===----------------------------------------------------------------------===//

#ifndef NEVERD_EVM_EMIT_EVMCEMITTER_H
#define NEVERD_EVM_EMIT_EVMCEMITTER_H

#include "neverd/evm/EVMIR.h"

#include "llvm/ADT/ArrayRef.h"
#include "llvm/ADT/STLFunctionalExtras.h"
#include "llvm/Support/Error.h"

#include <string>

namespace neverd::evm {

/// Controls the public entry name and optional explanatory instrumentation.
struct CEmitterOptions {
  std::string FunctionName = kDefaultExecutionFunctionName.str();
  bool EmitTraceHooks = true;
  bool EmitRecoveredComments = true;
};

/// Emits standalone C23 source, delegating environment-dependent semantics to
/// the documented host callback.
llvm::Expected<std::string> emitC(const EVMProgram &Program,
                                  const CEmitterOptions &Options = {});

enum class CJumpDispatch { Inline, Shared };
/// Emit a switch on the popped destination. Only decoded JUMPDESTs are valid.
void emitCJumpDispatch(llvm::raw_ostream &OS,
                       llvm::ArrayRef<uint64_t> Destinations);

/// Emit each instruction's C block to the stream selected by its bytecode PC.
void emitCInstructionBodies(
    const EVMLowIR &Low,
    llvm::function_ref<llvm::raw_ostream &(uint64_t)> StreamAt,
    bool EmitTraceHooks = false, CJumpDispatch Jumps = CJumpDispatch::Inline);

} // namespace neverd::evm

#endif // NEVERD_EVM_EMIT_EVMCEMITTER_H
