//===- SBFCEmitter.h - Solana SBF to portable C backend ---------*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//

#ifndef NEVERD_SBF_EMIT_SBFCEMITTER_H
#define NEVERD_SBF_EMIT_SBFCEMITTER_H

#include "neverd/sbf/SBFIR.h"
#include "neverd/sbf/emit/SBFSourceLimits.h"

#include "llvm/Support/Error.h"

#include <string>

namespace neverd::sbf {

struct CEmitterOptions {
  std::string FunctionName = kEntryFunctionName.str();
  bool IncludeAnalysisComments = true;
  bool PreferStructuredControlFlow = true;
  bool PartitionDispatcher = kPartitionDispatcherByDefault;
};

llvm::Expected<std::string> emitC(const SBFProgram &Program,
                                  const CEmitterOptions &Options = {});

/// Write the dispatch case for one lowered instruction, including its
/// transfers.
void emitCInstructionBody(llvm::raw_ostream &OS,
                          const MedInstruction &Instruction,
                          const SBFProgram &Program);

} // namespace neverd::sbf

#endif // NEVERD_SBF_EMIT_SBFCEMITTER_H
