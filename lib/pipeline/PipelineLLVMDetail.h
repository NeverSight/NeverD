//===- PipelineLLVMDetail.h - LLVM emission sharding details -*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//

#ifndef NEVERD_LIB_PIPELINE_PIPELINELLVMDETAIL_H
#define NEVERD_LIB_PIPELINE_PIPELINELLVMDETAIL_H

#include "neverd/backend/llvm/LLVMCallContract.h"
#include "neverd/pipeline/Pipeline.h"

#include "llvm/ADT/STLFunctionalExtras.h"

#include <map>
#include <string>
#include <utility>
#include <vector>

namespace neverd {

struct Pipeline::LLVMEmissionResult {
  std::unique_ptr<llvm::Module> Module;
  std::shared_ptr<LLVMSourceMap> Sources;
  uint64_t UnhandledValueIntrinsics = 0;
  bool LLVMVerifierFailed = false;
  std::string Error;
  /// The functions the module declares only, by index into the emitted
  /// functions, with why each body refused: their shard was emitted again
  /// without them.
  std::vector<std::pair<size_t, std::string>> LeftOut;
};

namespace pipeline_detail {

/// A source unit needs the same storage coordinates in serial and sharded
/// emission, even when no individual function needed analysis recovery.
bool needsOriginalImageStorage(const BinaryImage &Img,
                               const std::vector<MedFunc> &Funcs);

struct LLVMShardPlan {
  unsigned NumShards = 1;
  std::vector<unsigned> ShardOf;
};

/// Plan work-budget LPT emission shards independently of worker count. Native
/// C++ groups, SEH parent/callback closure and interior-code dependencies stay
/// in one weighted unit. Image supplies instruction-mode address normalization.
LLVMShardPlan planLLVMEmissionShards(const std::vector<MedFunc> &Funcs,
                                     const BinaryImage *Image = nullptr);

/// Leave out each body \p Refusals names, as a unit that names what it leaves
/// out does: the body stays declared with its source identity, \p Sources
/// forgets it, and \p LeftOut notes why by its index in \p Funcs, which
/// \p IndexOf gives for an entry. \p Forget hears each entry left out. False
/// where a refused body is no definition of \p Funcs.
bool leaveOutRefusedBodies(std::vector<ResolvedCallRefusal> &Refusals,
                           const std::vector<MedFunc> &Funcs,
                           const std::map<va_t, size_t> &IndexOf,
                           LLVMSourceMap *Sources,
                           std::vector<std::pair<size_t, std::string>> &LeftOut,
                           llvm::function_ref<void(va_t)> Forget = {});

/// Reconcile the resolved calls of a unit's optimized module and verify it,
/// as a shard does: where \p Omit, a body whose call the module cannot
/// reconcile is left out (leaveOutRefusedBodies) and the others are checked
/// again. \p AfterNormalize runs between the reconciliation and the
/// verifier. False, with \p Error, where the module stays inconsistent;
/// \p VerifierFailed says whether the verifier refused it.
bool reconcileOptimizedUnit(
    llvm::Module &M, const std::vector<MedFunc> &Funcs, LLVMSourceMap *Sources,
    bool Omit, std::vector<std::pair<size_t, std::string>> &LeftOut,
    std::string &Error, bool &VerifierFailed,
    llvm::function_ref<bool(std::string &)> AfterNormalize = {});

} // namespace pipeline_detail
} // namespace neverd

#endif // NEVERD_LIB_PIPELINE_PIPELINELLVMDETAIL_H
