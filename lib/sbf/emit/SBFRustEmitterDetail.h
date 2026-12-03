//===- SBFRustEmitterDetail.h - Private Rust backend helpers ----*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// Rendering helpers shared by the SBF Rust backend's translation units: the
/// module driver (SBFRustEmitter.cpp), per-instruction rendering
/// (SBFRustEmitterInstruction.cpp), and structured control flow
/// (SBFRustEmitterStructured.cpp).
///
/// This header is an implementation detail of the sbf/emit library and should
/// NOT be included by code outside lib/sbf/emit/.
///
//===----------------------------------------------------------------------===//

#ifndef NEVERD_SBF_EMIT_SBFRUSTEMITTERDETAIL_H
#define NEVERD_SBF_EMIT_SBFRUSTEMITTERDETAIL_H

#include "neverd/sbf/analysis/SBFDataflow.h"
#include "neverd/sbf/analysis/SBFStructuredCFG.h"
#include "neverd/sbf/emit/SBFRustEmitter.h"
#include "neverd/sbf/emit/SBFSourcePartition.h"

#include "llvm/ADT/StringRef.h"
#include "llvm/Support/Compiler.h"
#include "llvm/Support/raw_ostream.h"

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace neverd::sbf {
namespace LLVM_LIBRARY_VISIBILITY_NAMESPACE rust_emitter_detail {

/// A 64-bit literal in the generated Rust dialect.
std::string word(uint64_t Value);

/// Statically named VM register field. Avoids per-use array-index trait work
/// in the Rust frontend; the register bank is private generated state.
std::string reg(unsigned Register);

/// The Rust expression for the comparison \p Instruction performs.
std::string comparison(const MedInstruction &Instruction);

/// Render an instruction that falls through to the next slot. Returns false
/// for the control-flow forms, which the caller renders itself.
bool emitLinearInstruction(llvm::raw_ostream &OS,
                           const MedInstruction &Instruction,
                           llvm::StringRef Indent,
                           bool SharedMemoryFault = false);

/// Render one arm of the dispatch match, control flow included.
void emitInstruction(llvm::raw_ostream &OS, const MedInstruction &Instruction,
                     const SBFProgram &Program, bool InPartition = false);

/// Render shared call protocol helpers used by partitioned regions.
void emitCallHelpers(llvm::raw_ostream &OS, const SBFProgram &Program);

/// Memory callbacks record a fault for the region's single post-step check.
/// No following instruction executes before that check.
void emitMemoryHelpers(llvm::raw_ostream &OS, const SBFProgram &Program);

void emitPartitionedProgram(llvm::raw_ostream &OS, const SBFProgram &Program,
                            const MedInstructionIndex &BySlot,
                            const SourcePartition &Partition);

/// Render a validated structured control-flow plan. Returns false when the
/// plan contains a node this backend cannot render.
bool emitStructuredNodes(llvm::raw_ostream &OS, const SBFProgram &Program,
                         const MedInstructionIndex &BySlot,
                         const StructuredControlFlow &Plan,
                         llvm::StringRef Indent);

} // namespace LLVM_LIBRARY_VISIBILITY_NAMESPACE rust_emitter_detail
} // namespace neverd::sbf

#endif // NEVERD_SBF_EMIT_SBFRUSTEMITTERDETAIL_H
