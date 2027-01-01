//===- PipelineLLVM.cpp - Parallel LLVM pipeline emission ----------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// Sharded LLVM IR emission, optimization, and linking.
///
//===----------------------------------------------------------------------===//

#include "PipelineLLVMDetail.h"
#include "PipelineSourceOptimization.h"

#include "neverd/backend/RewriteSourceIdentity.h"
#include "neverd/backend/c/LLVMC/Win32RuntimeStorage.h"
#include "neverd/backend/llvm/LLVMCallContract.h"
#include "neverd/backend/llvm/LLVMSourceMap.h"
#include "neverd/backend/llvm/MedLLVMEmitter.h"
#include "neverd/ir/low/X86/AnalysisDispatch.h"
#include "neverd/ir/med/MedAnalysisDispatch.h"
#include "neverd/loader/BinaryImage.h"
#include "neverd/loader/LinuxKernelTypes.h"
#include "neverd/pipeline/Pipeline.h"
#include "neverd/support/StackSizeMain.h"

#include "llvm/ADT/DenseMap.h"
#include "llvm/ADT/STLExtras.h"
#include "llvm/Bitcode/BitcodeReader.h"
#include "llvm/Bitcode/BitcodeWriter.h"
#include "llvm/IR/BasicBlock.h"
#include "llvm/IR/Function.h"
#include "llvm/IR/Instruction.h"
#include "llvm/IR/LLVMContext.h"
#include "llvm/IR/Module.h"
#include "llvm/IR/ValueHandle.h"
#include "llvm/IR/Verifier.h"
#include "llvm/Linker/Linker.h"
#include "llvm/Support/Error.h"
#include "llvm/Support/MemoryBufferRef.h"
#include "llvm/Support/WithColor.h"
#include "llvm/Support/raw_ostream.h"

#include <algorithm>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <exception>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <set>
#include <string>
#include <utility>
#include <vector>

namespace neverd {

namespace {

/// Coordinates are valid only across serialization of this exact module.
/// They are discarded immediately after parsing its bitcode; transforms and
/// linking use weak LLVM handles again, never stale instruction ordinals.
struct SerializedSources {
  // A name identifies an external symbol across the link. A local name
  // can change, and two unnamed functions have the same empty spelling.
  std::map<va_t, std::string> Functions;
  std::map<va_t, size_t> LocalBodies;
  struct Observation {
    va_t Entry;
    sigs::LibraryOccurrence Occurrence;
    size_t Instruction;
    bool ExpressionDerived;
  };
  std::vector<Observation> Observations;
};

bool needsLocalSourceAnchor(const llvm::Function &F) {
  return !F.isDeclaration() && (!F.hasName() || F.hasLocalLinkage());
}

SerializedSources serializeSources(const LLVMSourceMap &Sources,
                                   const llvm::Module &Module) {
  SerializedSources Result;
  // Number instructions across this module. A function name and a local
  // ordinal give the same key to the first instruction of every unnamed body.
  llvm::DenseMap<const llvm::Function *, size_t> Locals;
  llvm::DenseMap<const llvm::Instruction *, size_t> Ordinals;
  for (const auto &Function : Module) {
    if (needsLocalSourceAnchor(Function))
      Locals.try_emplace(&Function, Locals.size());
    if (!Sources.Observations.empty())
      for (const auto &Block : Function)
        for (const auto &Instruction : Block)
          Ordinals.try_emplace(&Instruction, Ordinals.size());
  }
  for (const auto &[Entry, Handle] : Sources.Functions) {
    auto *Function = llvm::dyn_cast_or_null<llvm::Function>(Handle);
    if (!Function || Function->getParent() != &Module)
      continue;
    if (auto It = Locals.find(Function); It != Locals.end())
      Result.LocalBodies.emplace(Entry, It->second);
    else if (Function->hasName())
      Result.Functions.emplace(Entry, Function->getName().str());
  }
  for (const auto &Source : Sources.Observations) {
    auto *Instruction = llvm::dyn_cast_or_null<llvm::Instruction>(Source.Value);
    auto Found = Ordinals.find(Instruction);
    if (!Instruction || Found == Ordinals.end())
      continue;
    Result.Observations.push_back({Source.Function, Source.Occurrence,
                                   Found->second, Source.ExpressionDerived});
  }
  return Result;
}

using LocalSourceAnchors = std::vector<std::pair<va_t, llvm::WeakTrackingVH>>;

void restoreSources(const SerializedSources &Sources, llvm::Module &Module,
                    LLVMSourceMap &Result, LocalSourceAnchors &Anchors) {
  std::vector<llvm::Function *> Locals;
  std::vector<llvm::Instruction *> Instructions;
  for (auto &Function : Module) {
    if (needsLocalSourceAnchor(Function))
      Locals.push_back(&Function);
    if (!Sources.Observations.empty())
      for (auto &Block : Function)
        for (auto &Instruction : Block)
          Instructions.push_back(&Instruction);
  }
  for (const auto &[Entry, Name] : Sources.Functions)
    if (auto *Function = Module.getFunction(Name))
      Result.Functions[Entry] = Function;
  for (const auto &[Entry, Index] : Sources.LocalBodies)
    if (Index < Locals.size())
      Anchors.emplace_back(Entry, &Locals[Index]->getEntryBlock());
  for (const auto &Source : Sources.Observations)
    if (Source.Instruction < Instructions.size())
      Result.Observations.push_back({Source.Entry, Source.Occurrence,
                                     Instructions[Source.Instruction],
                                     Source.ExpressionDerived});
}

bool isFatalOptimizationStop(OptimizationStopReason Stop) {
  return Stop == OptimizationStopReason::InputInvalid ||
         Stop == OptimizationStopReason::VerificationFailed;
}

} // namespace

//===----------------------------------------------------------------------===//
// Parallel LLVM emission + optimization
//===----------------------------------------------------------------------===//

/// A missing binding in any clone can make that branch compare original
/// target addresses. All shards have to agree on their storage before the
/// first one is emitted.
static bool hasOnlyIndexedDispatches(const MedFunc &Func) {
  if (Func.JumpTables.empty())
    return true;
  std::map<va_t, const JumpTable *> Tables;
  for (const JumpTable &Table : Func.JumpTables)
    if (!hasIndexedX86Dispatch(Table) ||
        !Tables.try_emplace(Table.InsnAddr, &Table).second)
      return false;
  std::set<va_t> Bound;
  for (const MedBlock &Block : Func.Blocks)
    for (const MedOp &Op : Block.Ops) {
      if (Op.Opcode != NdOp::INDIR_BR)
        continue;
      const auto It = Tables.find(Op.Addr);
      if (It == Tables.end() || Op.NumInputs != 1 || Op.Inputs[0].isConst() ||
          !directSwitchSelector(Func, *It->second, Block.Id))
        return false;
      Bound.insert(Op.Addr);
    }
  return Bound.size() == Tables.size();
}

bool pipeline_detail::needsOriginalImageStorage(
    const BinaryImage &Img, const std::vector<MedFunc> &Funcs) {
  // A displayed PE32 registration defers the native frame proof. Its
  // structured C still owns ordinary program data, including format strings.
  // Preserve linked storage for incomplete bodies, C++ continuations and
  // dispatches that may need to compare original target addresses.
  if (Img.Arch == Arch::X86 && Img.isCOFF() && Img.Bits == Bitness::Bits32 &&
      !Img.IsRelocatable) {
    const auto DisplayedSEH = [](const MedFunc &F) {
      return F.AnalysisOnly && F.ExceptionMetadata &&
             F.ExceptionMetadata->Registration && !F.ExceptionMetadata->Cxx &&
             !F.ExceptionMetadata->Registration->Scopes.empty() &&
             F.RegistrationStates && F.RegistrationStates->Display;
    };
    if (llvm::any_of(Funcs, DisplayedSEH))
      return llvm::any_of(Funcs, [&](const MedFunc &F) {
        // A runtime routine may be complete in its own right and still
        // observe the shared layout of several fields through one pointer.
        if (c_detail::needsWin32RuntimeStorage(Img, F.Entry))
          return true;
        if (!F.AnalysisOnly)
          return false;
        if (!F.CompleteLiftCoverage || F.SkippedSSA ||
            F.HasUnresolvedSEHFrame || !F.TruncatedPathAddresses.empty() ||
            !F.UnsafeIndirectBranchAddresses.empty() ||
            (!DisplayedSEH(F) && (F.JumpTables.empty() || F.ExceptionMetadata ||
                                  F.RegistrationStates)))
          return true;
        return !hasOnlyIndexedDispatches(F);
      });
  }
  // Like the single-entry source view, a kernel unit references the linked
  // image, including per-CPU and zero-fill storage, not a process copy.
  return ((Img.Arch == Arch::AArch64 ||
           ((Img.Arch == Arch::X86 || Img.Arch == Arch::X64) && Img.isELF())) &&
          isLinuxKernelTypeImage(Img)) ||
         llvm::any_of(Funcs, [](const MedFunc &F) { return F.AnalysisOnly; });
}

Pipeline::LLVMEmissionResult Pipeline::emitLLVMSharded(
    const std::vector<MedFunc> &Funcs, llvm::LLVMContext &Ctx, Arch TheArch,
    const std::vector<std::pair<va_t, std::string>> &Imports,
    const BinaryImage &Img, BinaryFormat Fmt, bool NoOpt, unsigned NumThreads,
    bool RecordSources, llvm::ArrayRef<sigs::LibraryRecognition> Recognitions,
    const DebugContext *Dbg, const SourceViewOptions &View,
    const std::set<va_t> *PrototypeArgumentCallees,
    bool PreserveUnknownSourceValues,
    llvm::ArrayRef<MedFunc> SourceCalleeDeclarations, bool OmitRefusedBodies,
    bool AnalysisRecoveryForSource) {
  const size_t N = Funcs.size();
  const bool OriginalAnalysisImage =
      AnalysisRecoveryForSource &&
      pipeline_detail::needsOriginalImageStorage(Img, Funcs);
  NumThreads = std::max(
      1u, std::min<unsigned>(NumThreads, static_cast<unsigned>(N ? N : 1)));
  const pipeline_detail::LLVMShardPlan ShardPlan =
      pipeline_detail::planLLVMEmissionShards(Funcs, &Img);
  auto configure = [&](MedLLVMEmitter &Emitter) {
    // The shards' masks partition the unit, and a body left out is noted.
    Emitter.setMaskedBodiesOwnedElsewhere(true);
    Emitter.setPreserveUnknownSourceValues(PreserveUnknownSourceValues);
    Emitter.setAnalysisRecoveryForSource(AnalysisRecoveryForSource);
    Emitter.setOriginalImageStorageForSource(OriginalAnalysisImage);
    Emitter.setSourceCalleeDeclarations(SourceCalleeDeclarations);
    Emitter.setDebugContext(Dbg);
    Emitter.setPrototypeArgumentCallees(PrototypeArgumentCallees);
  };
  // What a shard checks of the bodies other shards write, and reads from
  // every body, is the unit's: check it once, not once a shard.
  std::shared_ptr<const MedLLVMEmitter::CheckedUnit> Checked;
  if (ShardPlan.NumShards > 1) {
    MedLLVMEmitter Checker;
    configure(Checker);
    Checked = Checker.checkUnitForShards(Funcs, TheArch, &Img);
  }
  auto EmitShard = [&](unsigned S, llvm::LLVMContext &ShardCtx) {
    std::vector<char> Mask(N, 0);
    for (size_t I = 0; I < N; ++I)
      Mask[I] = (ShardPlan.ShardOf[I] == S);
    LLVMEmissionResult Result;
    // Where the unit names what it leaves out, a body that refuses a stale
    // address, or whose contract the emitter refuses before any module,
    // stays declared only, with why, and the shard is emitted again without
    // it: one refusal must not cost the unit every other definition. Each
    // round leaves out at least one body.
    for (;;) {
      MedLLVMEmitter Emitter;
      configure(Emitter);
      Emitter.setCheckedUnit(Checked);
      Result.Sources.reset();
      if (RecordSources) {
        Result.Sources = std::make_shared<LLVMSourceMap>();
        Emitter.setSourceMap(Result.Sources.get());
      }
      try {
        // runLLVMShardPipeline verifies each attempt before optimization.
        Result.Module = Emitter.emitImpl(
            Funcs, ShardCtx, "neverd_output", TheArch, Imports, &Img, Fmt,
            /*MergeableGlobals=*/true, &Mask,
            MedLLVMEmitter::Verification::ShardPipeline);
      } catch (const std::exception &) {
        // Any other error, and a refusal the unit cannot name, fails the
        // shard with the emitter's text.
        if (!OmitRefusedBodies || Emitter.refusedBodies().empty())
          throw;
        Result.Module.reset();
      }
      Result.UnhandledValueIntrinsics = Emitter.unhandledValueIntrinsicCount();
      if (Result.Module || !OmitRefusedBodies ||
          Emitter.refusedBodies().empty()) {
        // A unit that cannot leave a refused body out fails with why.
        if (!Result.Module && !Emitter.refusedBodies().empty())
          Result.Error = Emitter.refusedBodies().front().Reason;
        break;
      }
      for (const MedLLVMEmitter::RefusedBody &Refused :
           Emitter.refusedBodies()) {
        Mask[Refused.Index] = 0;
        Result.LeftOut.emplace_back(Refused.Index, Refused.Reason);
      }
    }
    if (Result.Sources)
      Result.Sources->preserveExpressionOrigins(Recognitions);
    return Result;
  };
  return runLLVMShardPipeline(Funcs, Ctx, ShardPlan.NumShards, NumThreads,
                              NoOpt, EmitShard, View, OmitRefusedBodies);
}

Pipeline::LLVMEmissionResult Pipeline::runLLVMShardPipeline(
    const std::vector<MedFunc> &Funcs, llvm::LLVMContext &Ctx,
    unsigned NumShards, unsigned NumThreads, bool NoOpt,
    llvm::function_ref<LLVMEmissionResult(unsigned, llvm::LLVMContext &)> Emit,
    const SourceViewOptions &View, bool OmitRefusedBodies) {
  LLVMEmissionResult Result;
  if (NumShards == 0) {
    Result.Error = "LLVM shard planning failed: no shards";
    return Result;
  }
  NumThreads = std::max(1u, std::min(NumThreads, NumShards));
  struct ShardResult {
    std::string Bitcode;
    std::optional<SerializedSources> Sources;
    uint64_t UnhandledValueIntrinsics = 0;
    bool LLVMVerifierFailed = false;
    std::string Error;
    std::vector<std::pair<size_t, std::string>> LeftOut;
  };
  std::vector<ShardResult> Shards(NumShards);
  auto appendError = [&](const std::string &Error) {
    if (!Result.Error.empty())
      Result.Error += "\n";
    Result.Error += Error;
  };
  std::string Phase = "initialization";
  try {
    // Warm up LLVM's lazily-initialized global state (pass registries, managed
    // statics) single-threaded before the parallel region touches it from many
    // threads at once through optimizeModule.  Once per process suffices.
    static std::once_flag WarmupOnce;
    std::call_once(WarmupOnce, [] {
      llvm::LLVMContext WarmCtx;
      llvm::Module Warm("neverd_warmup", WarmCtx);
      OptimizationOptions Options;
      OptimizationResult Result = optimizeModule(Warm, Options);
      if (isFatalOptimizationStop(Result.Stop))
        llvm::WithColor::warning() << "pipeline: LLVM optimizer warmup failed: "
                                   << optimizationStopMessage(Result) << "\n";
      promoteScaffoldingAllocas(Warm);
    });

    // The body a resolved call refuses is found by its source identity, in a
    // shard as after the link below.
    std::map<va_t, size_t> IndexOf;
    if (OmitRefusedBodies)
      for (size_t I = 0; I < Funcs.size(); ++I)
        IndexOf.emplace(Funcs[I].Entry, I);
    // A shard owns its context, module, counters and diagnostic slot. Cross-
    // context transfer goes through bitcode, and at most NumThreads modules are
    // live at once. Worker callbacks never publish a partial linked module.
    auto runShard = [&](unsigned S) {
      ShardResult &Shard = Shards[S];
      const char *ShardPhase = "emission";
      auto fail = [&](const std::string &Detail) {
        Shard.Error = "LLVM shard " + std::to_string(S) + " " + ShardPhase +
                      " failed: " + Detail;
      };
      try {
        std::optional<llvm::LLVMContext> ShardCtx;
        LLVMEmissionResult Emission;
        auto &M = Emission.Module;
        const auto EmitVerified = [&]() {
          ShardPhase = "emission";
          Emission = Emit(S, ShardCtx.emplace());
          Shard.UnhandledValueIntrinsics = Emission.UnhandledValueIntrinsics;
          Shard.LLVMVerifierFailed = Emission.LLVMVerifierFailed;
          Shard.LeftOut = std::move(Emission.LeftOut);
          if (!Emission.Error.empty()) {
            fail(Emission.Error);
            return false;
          }
          if (!M) {
            fail("emitter returned no module");
            return false;
          }
          ShardPhase = "verification";
          std::string VerifyError;
          llvm::raw_string_ostream VerifyStream(VerifyError);
          if (llvm::verifyModule(*M, &VerifyStream)) {
            Shard.LLVMVerifierFailed = true;
            fail(VerifyError);
            return false;
          }
          return true;
        };
        if (!EmitVerified())
          return;
        if (NoOpt) {
          ShardPhase = "canonicalization";
          promoteScaffoldingAllocas(*M);
          if (Emission.Sources)
            Emission.Sources->refreshExpressionOrigins();
        } else {
          // No other stage sees a shard before serialization. Optimize its
          // verified module directly while its source handles are private.
          ShardPhase = "optimization";
          const auto Owned =
              tryOptimizeOwnedSourceModule(*M, Emission.Sources.get(), View);
          if (Owned == OwnedSourceResult::Rebuild) {
            // A rejected pass may have changed both the module and its
            // handles. Discard them before replacing their context. Only
            // this shard is replayed, once, with transactional fallback.
            Emission = {};
            if (!EmitVerified())
              return;
          }
          if (Owned != OwnedSourceResult::Optimized) {
            ShardPhase = "optimization";
            OptimizationResult Optimization =
                optimizeOrPromoteModule(*M, Emission.Sources.get(), View);
            if (Optimization.Stop == OptimizationStopReason::InputInvalid) {
              // The shard was verified above. A function whose native EH
              // contract blocks the rewrite keeps its body out of
              // value-changing passes, the shard's others optimized
              // (keepBlockedBodies); where every function blocks, or the
              // schema marker is invalid, the shared helper promoted the
              // temporary allocas alone.
            } else if (isFatalOptimizationStop(Optimization.Stop)) {
              Shard.LLVMVerifierFailed = true;
              fail(optimizationStopMessage(Optimization));
              return;
            }
          }
        }
        ShardPhase = "post-optimization verification";
        // Optimization can make a call direct that was not (threading a
        // selected callee into each arm). Where the unit names what it leaves
        // out, a body whose resolved call then fits no recovered binding is
        // declared only, with its source identity and why, as the link below
        // leaves one out: one refusal must not cost the unit its other
        // definitions.
        std::vector<ResolvedCallRefusal> Refusals;
        auto *Collect = OmitRefusedBodies ? &Refusals : nullptr;
        bool LeftOutBodies = false;
        const auto Reconciled = [&](bool Kept) {
          if (Kept)
            return true;
          if (!Collect || !pipeline_detail::leaveOutRefusedBodies(
                              Refusals, Funcs, IndexOf, Emission.Sources.get(),
                              Shard.LeftOut))
            return false;
          LeftOutBodies = true;
          return true;
        };
        std::string FinalVerifyError;
        llvm::raw_string_ostream FinalVerifyStream(FinalVerifyError);
        if (!Reconciled(normalizeResolvedLLVMCalls(*M, Emission.Sources.get(),
                                                   false, Collect))) {
          fail("resolved call signature mismatch");
          return;
        }
        if (llvm::verifyModule(*M, &FinalVerifyStream)) {
          Shard.LLVMVerifierFailed = true;
          fail(FinalVerifyError);
          return;
        }
        if (!Reconciled(
                validateResolvedLLVMCallSignatures(*M, false, Collect)) ||
            (LeftOutBodies && !validateResolvedLLVMCallSignatures(*M))) {
          fail("resolved call signature mismatch");
          return;
        }
        ShardPhase = "serialization";
        if (Emission.Sources)
          Shard.Sources = serializeSources(*Emission.Sources, *M);
        llvm::raw_string_ostream Stream(Shard.Bitcode);
        llvm::WriteBitcodeToFile(*M, Stream);
        if (Shard.Bitcode.empty())
          fail("empty bitcode");
      } catch (const std::exception &Error) {
        fail(Error.what());
      } catch (...) {
        fail("unknown exception");
      }
    };
    Phase = "worker execution";
    if (NumThreads == 1) {
      for (unsigned S = 0; S < NumShards; ++S)
        runShard(S);
    } else {
      std::atomic<unsigned> Next{0};
      auto Worker = [&] {
        for (unsigned S;
             (S = Next.fetch_add(1, std::memory_order_relaxed)) < NumShards;)
          runShard(S);
      };
      runWithLargeStackThreads(NumThreads, Worker);
    }

    // Collect owned outcomes only after every worker has finished. Keep errors
    // in shard order, regardless of which worker completed first.
    for (unsigned S = 0; S < NumShards; ++S) {
      const ShardResult &Shard = Shards[S];
      Result.UnhandledValueIntrinsics += Shard.UnhandledValueIntrinsics;
      Result.LLVMVerifierFailed |= Shard.LLVMVerifierFailed;
      Result.LeftOut.insert(Result.LeftOut.end(), Shard.LeftOut.begin(),
                            Shard.LeftOut.end());
      if (!Shard.Error.empty())
        appendError(Shard.Error);
      else if (Shard.Bitcode.empty())
        appendError("LLVM shard " + std::to_string(S) +
                    " serialization failed: missing bitcode");
    }
    if (!Result.Error.empty())
      return Result;

    // Serial link into the caller's context, in shard order for determinism.
    // Each shard's bitcode is released as soon as it is linked.
    auto Linked = std::make_unique<llvm::Module>("neverd_output", Ctx);
    llvm::Linker Linker(*Linked);
    unsigned LinkedShards = 0;
    std::map<va_t, std::string> LinkedFunctionNames;
    for (unsigned S = 0; S < NumShards; ++S) {
      std::string ShardBC = std::move(Shards[S].Bitcode);
      Shards[S].Bitcode.clear();
      Shards[S].Bitcode.shrink_to_fit();
      Phase = "shard " + std::to_string(S) + " bitcode parsing";
      auto Buffer = llvm::MemoryBufferRef(ShardBC, "neverd_shard");
      auto Module = llvm::parseBitcodeFile(Buffer, Ctx);
      if (!Module) {
        Result.Error =
            "LLVM " + Phase + " failed: " + llvm::toString(Module.takeError());
        return Result;
      }
      Phase = "shard " + std::to_string(S) + " linking";
      LocalSourceAnchors Anchors;
      if (Shards[S].Sources) {
        if (!Result.Sources)
          Result.Sources = std::make_shared<LLVMSourceMap>();
        restoreSources(*Shards[S].Sources, **Module, *Result.Sources, Anchors);
        LinkedFunctionNames.insert(Shards[S].Sources->Functions.begin(),
                                   Shards[S].Sources->Functions.end());
      }
      if (Linker.linkInModule(std::move(*Module))) {
        Result.Error = "LLVM " + Phase + " failed";
        return Result;
      }
      // The linker moves blocks out of the old Function. Its entry block
      // follows the body even when a local symbol is renamed or anonymous.
      for (const auto &[Entry, Handle] : Anchors)
        if (auto *Block = llvm::dyn_cast_or_null<llvm::BasicBlock>(Handle);
            Block && Block->getModule() == Linked.get())
          Result.Sources->Functions[Entry] = Block->getParent();
      ++LinkedShards;
    }
    if (LinkedShards != NumShards) {
      Result.Error = "LLVM shard linking failed: incomplete module";
      return Result;
    }
    // A body whose resolved call the declaration another shard linked
    // cannot take is left out, as a shard leaves out a body it refuses, where
    // the unit names what it leaves out: it stays declared, with its source
    // identity, and why is noted.  The body is found by that identity, which
    // a name a shard disambiguated (`write_str_10002F90C`) still carries.
    std::vector<ResolvedCallRefusal> Refusals;
    auto *Collect = OmitRefusedBodies ? &Refusals : nullptr;
    bool LeftOutBodies = false;
    const auto Reconciled = [&](bool Kept) {
      if (Kept)
        return true;
      if (!Collect ||
          !pipeline_detail::leaveOutRefusedBodies(
              Refusals, Funcs, IndexOf, Result.Sources.get(), Result.LeftOut,
              [&](va_t Entry) { LinkedFunctionNames.erase(Entry); }))
        return false;
      LeftOutBodies = true;
      return true;
    };
    if (!Reconciled(normalizeResolvedLLVMCalls(*Linked, Result.Sources.get(),
                                               false, Collect)) ||
        !Reconciled(
            validateResolvedLLVMCallSignatures(*Linked, false, Collect)) ||
        (LeftOutBodies && !validateResolvedLLVMCallSignatures(*Linked))) {
      Result.Error =
          "LLVM shard linking failed: resolved call signature mismatch";
      return Result;
    }
    // The linker may move a body into an existing declaration and delete its
    // old Function without RAUW. Rebind the explicitly serialized entry/name
    // pairs after this exact link, before any further transformation.
    if (Result.Sources)
      for (const auto &[Entry, Name] : LinkedFunctionNames)
        Result.Sources->Functions[Entry] = Linked->getFunction(Name);
    Phase = "function ordering";

    // Restore input order after sharding. The entry function must still
    // start .text at offset zero. Prepending in reverse makes the first
    // occurrence of a repeated name win. Unlisted imports and helpers
    // retain their relative link order after all the named functions.
    auto &Functions = Linked->getFunctionList();
    for (const MedFunc &Input : llvm::reverse(Funcs)) {
      if (Input.Name.empty())
        continue;
      auto *F = Linked->getFunction(Input.Name);
      if (F && F != &Functions.front())
        Functions.splice(Functions.begin(), Functions, F->getIterator());
    }

    Result.Module = std::move(Linked);
  } catch (const std::exception &Error) {
    appendError("LLVM " + Phase + " failed: " + Error.what());
  } catch (...) {
    appendError("LLVM " + Phase + " failed: unknown exception");
  }
  return Result;
}

bool pipeline_detail::leaveOutRefusedBodies(
    std::vector<ResolvedCallRefusal> &Refusals,
    const std::vector<MedFunc> &Funcs, const std::map<va_t, size_t> &IndexOf,
    LLVMSourceMap *Sources,
    std::vector<std::pair<size_t, std::string>> &LeftOut,
    llvm::function_ref<void(va_t)> Forget) {
  for (ResolvedCallRefusal &Refusal : Refusals) {
    llvm::Function &Body = *Refusal.Caller;
    auto Identity = rewrite_source::getOriginalVA(Body);
    if (!Identity) {
      llvm::consumeError(Identity.takeError());
      return false;
    }
    const auto Index = *Identity ? IndexOf.find(**Identity) : IndexOf.end();
    if (Index == IndexOf.end() || Body.isDeclaration())
      return false;
    const va_t Entry = Funcs[Index->second].Entry;
    if (Sources)
      for (auto It = Sources->Functions.begin();
           It != Sources->Functions.end();)
        It = It->second == &Body ? Sources->Functions.erase(It) : std::next(It);
    if (Forget)
      Forget(Entry);
    Body.deleteBody();
    rewrite_source::setOriginalVA(Body, Entry);
    LeftOut.emplace_back(Index->second, std::move(Refusal.Reason));
  }
  Refusals.clear();
  return true;
}

} // namespace neverd
