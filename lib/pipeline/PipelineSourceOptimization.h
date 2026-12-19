//===- PipelineSourceOptimization.h - Private source module optimization
//----===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//

#ifndef NEVERD_PIPELINE_PIPELINESOURCEOPTIMIZATION_H
#define NEVERD_PIPELINE_PIPELINESOURCEOPTIMIZATION_H

namespace llvm {
class Module;
}

namespace neverd {
class LLVMSourceMap;
struct SourceViewOptions;

/// Only a refusal before the first pass leaves the input and its source
/// handles available for the transactional fallback. Once a pass has run,
/// a failed check requires a fresh emission even if no change was reported.
enum class OwnedSourceResult { Optimized, Unchanged, Rebuild };

/// Optimize a freshly emitted, LLVM-verified module whose only live observers
/// belong to Sources.
OwnedSourceResult tryOptimizeOwnedSourceModule(llvm::Module &Mod,
                                               LLVMSourceMap *Sources,
                                               const SourceViewOptions &View);
} // namespace neverd

#endif
