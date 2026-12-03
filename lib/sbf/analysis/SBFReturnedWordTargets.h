//===- SBFReturnedWordTargets.h - Returning object field proofs -*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//

#ifndef NEVERD_LIB_SBF_ANALYSIS_SBFRETURNEDWORDTARGETS_H
#define NEVERD_LIB_SBF_ANALYSIS_SBFRETURNEDWORDTARGETS_H

#include "neverd/sbf/analysis/SBFCallXContexts.h"

#include "llvm/ADT/STLFunctionalExtras.h"

#include <map>

namespace neverd::sbf {

using DirectGuestCallee =
    llvm::function_ref<std::optional<size_t>(const MedInstruction &)>;

/// Discharge unresolved load-based uses from the start of their recorded
/// invocation. All predecessors and every normally returning guest exit must
/// agree. Optional work draws on the remaining context-query budget.
void recoverReturnedWordTargets(
    const SBFProgram &Program, const MedInstructionIndex &Index,
    const std::map<size_t, size_t> &Entries, llvm::ArrayRef<size_t> Offsets,
    llvm::ArrayRef<size_t> Successors, llvm::ArrayRef<uint8_t> MayReturn,
    DirectGuestCallee Direct, llvm::MutableArrayRef<CallXContextEvidence> Sites,
    size_t &Visits, uint64_t Retained, uint64_t &PeakRetained,
    llvm::function_ref<void(CallXContextEvidence &, uint64_t)> Publish);

} // namespace neverd::sbf

#endif // NEVERD_LIB_SBF_ANALYSIS_SBFRETURNEDWORDTARGETS_H
