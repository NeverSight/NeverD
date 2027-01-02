//===- NeverDCAPI.cpp - C API: session lifecycle and core queries
//----------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// Session lifecycle, function list, lookup helpers, raw-byte access,
/// error handling, memory management, session metadata, and version.
///
/// Additional C API domains live in sibling files:
///   NeverDCAPIDisasm.cpp      — disassembly (JSON + text)
///   NeverDCAPIInfo.cpp        — info panels and address resolution
///   NeverDCAPIGraph.cpp       — xrefs, CFG, and call graph
///   NeverDCAPISearch.cpp      — search and diff
///   NeverDCAPIDecompile.cpp   — decompile, IR dump, lift, inject
///   NeverDCAPITargetConfig.cpp — EVM and SBF analysis configuration
///   NeverDCAPIPatch.cpp       — patch operations
///   NeverDCAPIRoundtrip.cpp   — lift-to-object verification
///   NeverDCAPIPersist.cpp     — annotations and renames
///   NeverDCAPISigs.cpp        — FLIRT signatures
///   NeverDCAPIBench.cpp       — benchmark support
///
//===----------------------------------------------------------------------===//

#include "JSONText.h"
#include "LoadOptions.h"
#include "NativeMobileSession.h"
#include "NativePhaseTrace.h"
#include "NativeSnapshotSession.h"
#include "ProcessorImage.h"
#include "SessionImpl.h"

#include "neverd/ArchSupport.h"
#include "neverd/Common.h"
#include "neverd/debug/DebugInfoDiscovery.h"
#include "neverd/debug/PDBFunctionNameHint.h"
#include "neverd/debug/PDBLoader.h"
#include "neverd/debug/SymbolStore.h"
#include "neverd/decode/Decoder.h"
#include "neverd/ir/low/FuncDetector.h"
#include "neverd/loader/Archive/MemberChoice.h"
#include "neverd/loader/COFF/COFFLoaderUtils.h"
#include "neverd/loader/COFF/HybridView.h"
#include "neverd/loader/ELF/SBFELFLoader.h"
#include "neverd/loader/LinuxBoot.h"
#include "neverd/loader/MachO/MachOLoader.h"
#include "neverd/loader/MachO/UniversalSliceLoad.h"
#include "neverd/loader/ObjectFileUtils.h"
#include "neverd/loader/StaticSymbolTable.h"
#include "neverd/loader/SymbolDecoration.h"
#include "neverd/pipeline/Limits.h"
#include "neverd/sbf/analysis/SBFAnalysisLimits.h"
#include "neverd/sbf/analysis/SBFFunctionBody.h"
#include "neverd/sdk/Limits.h"
#include "neverd/sdk/NeverDPlugin.h"
#include "neverd/support/BinaryLoading.h"
#include "neverd/support/FilePath.h"
#include "neverd/support/Parallel.h"
#include "neverd/support/ProjectDatabase.h"
#include "neverd/support/ProjectFiles.h"
#include "neverd/support/StackSizeMain.h"

#include "llvm/ADT/DenseMap.h"
#include "llvm/ADT/STLExtras.h"
#include "llvm/ADT/Sequence.h"
#include "llvm/Object/Binary.h"
#include "llvm/Object/COFF.h"
#include "llvm/Support/Format.h"
#include "llvm/Support/JSON.h"
#include "llvm/Support/MemoryBuffer.h"
#include "llvm/Support/raw_ostream.h"
#include "llvm/Support/xxhash.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <exception>
#include <iterator>
#include <memory>
#include <stdexcept>
#include <utility>

using namespace neverd;
using namespace neverd::sdk;

namespace neverd::sdk {

uint64_t Session::spelledFunction(const FuncInfo &F) {
  return llvm::xxh3_64bits(F.Name) ^ (F.Entry * 0x9E3779B97F4A7C15ULL);
}

std::optional<size_t> Session::functionIndexNamed(llvm::StringRef Name) {
  // One CLI query usually asks for the spelling already in the list. Index
  // the full inventory on repeated lookups, alias lookup or explicit warmup.
  if (!Name.empty() && !NameIndex &&
      !std::exchange(HasQueriedFunctionName, true)) {
    const auto Found = llvm::find_if(
        Functions, [&](const FuncInfo &F) { return F.Name == Name; });
    if (Found != Functions.end())
      return Found - Functions.begin();
  }

  // The list an image's functions make is read once for every name looked up
  // in it, rather than once for each.  Its names derived again, it may read the
  // same: then the index stands.
  if (NameIndex && NameIndex->Revision != FunctionListRevision &&
      NameIndex->List == Functions.data() &&
      NameIndex->Count == Functions.size() &&
      llvm::all_of(llvm::seq<size_t>(0, Functions.size()), [&](size_t I) {
        return NameIndex->Spelled[I] == spelledFunction(Functions[I]);
      }))
    NameIndex->Revision = FunctionListRevision;
  if (!NameIndex || NameIndex->Revision != FunctionListRevision ||
      NameIndex->List != Functions.data() ||
      NameIndex->Count != Functions.size()) {
    FunctionNameIndex Index{FunctionListRevision,
                            Functions.data(),
                            Functions.size(),
                            {},
                            {},
                            {},
                            {},
                            {}};
    Index.FirstNamed.reserve(Functions.size());
    Index.FirstAt.reserve(Functions.size());
    Index.Spelled.reserve(Functions.size());
    for (size_t I = 0; I < Functions.size(); ++I) {
      if (!Index.FirstNamed.try_emplace(Functions[I].Name, I).second)
        Index.Shared.insert(Functions[I].Name);
      Index.FirstAt.try_emplace(Functions[I].Entry, I);
      Index.Spelled.push_back(spelledFunction(Functions[I]));
    }
    for (const Export &Exp : Img.Exports)
      Index.Exported[Exp.Name].push_back(Exp.Addr);
    NameIndex = std::move(Index);
  }
  const auto Lookup = [&](llvm::StringRef Spelling) -> std::optional<size_t> {
    if (const auto Named = NameIndex->FirstNamed.find(Spelling.str());
        Named != NameIndex->FirstNamed.end())
      return Named->second;
    if (const auto Exported = NameIndex->Exported.find(Spelling.str());
        Exported != NameIndex->Exported.end())
      for (const va_t Addr : Exported->second)
        if (const auto At = NameIndex->FirstAt.find(Addr);
            At != NameIndex->FirstAt.end())
          return At->second;
    return std::nullopt;
  };
  if (const auto Exact = Lookup(Name))
    return Exact;
  // A function the user renamed is still found by the name it had before,
  // as the linkage name or the name analysis gave it.
  if (!Name.empty())
    for (size_t I = 0; I < Functions.size(); ++I) {
      const FuncInfo &F = Functions[I];
      if (!Renames.count(F.Entry))
        continue;
      if (F.LinkageName == Name)
        return I;
      if (const auto It = OriginalNames.find(F.Entry);
          It != OriginalNames.end() && It->second == Name)
        return I;
    }
  // Keep the image's spelling and exact-name precedence. A Mach-O caller may
  // also name a function by the C spelling before its one ABI underscore.
  if (Img.isMachO() && !Name.empty())
    return Lookup(symbolOfCName(Name, Img.Format, Img.Arch));
  return std::nullopt;
}

std::optional<size_t> Session::functionIndexAt(va_t Entry) {
  using EntryInfo = llvm::DenseMapInfo<va_t>;
  const auto Reserved = [](va_t Address) {
    return Address == EntryInfo::getEmptyKey() ||
           Address == EntryInfo::getTombstoneKey();
  };
  if (Reserved(Entry)) {
    for (size_t I = 0; I < Functions.size(); ++I)
      if (Functions[I].Entry == Entry)
        return I;
    return std::nullopt;
  }
  if (!EntryIndex || EntryIndex->Revision != FunctionListRevision ||
      EntryIndex->List != Functions.data() ||
      EntryIndex->Count != Functions.size()) {
    FunctionEntryIndex Index{FunctionListRevision, Functions.data(),
                             Functions.size(),
                             llvm::DenseMap<va_t, size_t>(Functions.size())};
    for (size_t I = 0; I < Functions.size(); ++I)
      if (!Reserved(Functions[I].Entry))
        Index.FirstAt.try_emplace(Functions[I].Entry, I);
    EntryIndex = std::move(Index);
  }
  if (const auto At = EntryIndex->FirstAt.find(Entry);
      At != EntryIndex->FirstAt.end())
    return At->second;
  return std::nullopt;
}

uint64_t listedFunctionSize(const LowFunc &Function,
                            llvm::ArrayRef<va_t> SortedEntries) {
  if (!Function.SizeFromBlocks)
    return Function.OriginalSize;
  const uint64_t Size = Function.contiguousSize([&](va_t Begin, va_t End) {
    const auto Next = llvm::lower_bound(SortedEntries, Begin);
    return Next != SortedEntries.end() && *Next < End;
  });
  return Size ? std::min(Size, Function.OriginalSize) : Function.OriginalSize;
}

uint64_t Session::listedFunctionDisplaySize(va_t Entry) {
  const FuncInfo *Listed = listedFunctionAt(Entry);
  if (!Listed)
    return 0;
  va_t Bound = InvalidVA;
  if (functionsInAddressOrder()) {
    const auto Next = std::upper_bound(
        Functions.begin(), Functions.end(), Entry,
        [](va_t E, const FuncInfo &F) { return E < F.Entry; });
    if (Next != Functions.end())
      Bound = Next->Entry;
  } else {
    for (const FuncInfo &F : Functions)
      if (F.Entry > Entry && F.Entry < Bound)
        Bound = F.Entry;
  }
  const Section *Sec = Img.getSectionFor(Entry);
  const Segment *Seg = Img.getSegmentFor(Entry);
  va_t RegionEnd = InvalidVA;
  if (Sec && Sec->Size <= InvalidVA - Sec->VA)
    RegionEnd = Sec->VA + Sec->Size;
  else if (Seg && Seg->Size <= InvalidVA - Seg->VA)
    RegionEnd = Seg->VA + Seg->Size;
  if (RegionEnd > Entry)
    Bound = std::min(Bound, RegionEnd);
  const uint64_t Extent = Bound > Entry && Bound != InvalidVA ? Bound - Entry : 0;
  // Mach-O nlist and compact-unwind entries carry no size at all, so a
  // zero there is unknown rather than disproven. Everywhere else a zero
  // is the loader's verdict: filling it with the distance to the next
  // entry would resurrect an extent the proofs rejected.
  if (Listed->Size == 0)
    // Mach-O entries and PE leaves without .pdata have no stated size.
    // ELF zero is the loader's verdict after a rejected extent proof.
    return (Img.isMachO() || Img.isCOFF()) ? Extent : 0;
  // The clamp to the nearest following entry is a Mach-O display
  // heuristic: nlist aliases there routinely overlap. Everywhere else the
  // loader proves or states each size, and legitimate extents do span
  // further entries - a proven exception-vector array covers its labelled
  // hardware slots, and an ELF CFI jump-table group states one size for
  // all of its slot aliases. Clamping those would discard every byte
  // past the first interior entry.
  if (!Img.isMachO())
    return Listed->Size;
  return Extent ? std::min<uint64_t>(Listed->Size, Extent) : Listed->Size;
}

const FuncInfo *Session::listedFunctionAt(va_t Entry) {
  if (functionsInAddressOrder()) {
    const auto At = llvm::partition_point(
        Functions, [&](const FuncInfo &F) { return F.Entry < Entry; });
    return At != Functions.end() && At->Entry == Entry ? &*At : nullptr;
  }
  if (const auto Index = functionIndexAt(Entry))
    return &Functions[*Index];
  return nullptr;
}

bool Session::functionsInAddressOrder() {
  if (!FunctionOrder || FunctionOrder->Revision != FunctionListRevision ||
      FunctionOrder->List != Functions.data() ||
      FunctionOrder->Count != Functions.size()) {
    const auto ByEntry = [](const FuncInfo &Left, const FuncInfo &Right) {
      return Left.Entry < Right.Entry;
    };
    FunctionOrder = FunctionOrderCheck{
        FunctionListRevision, Functions.data(), Functions.size(),
        std::is_sorted(Functions.begin(), Functions.end(), ByEntry)};
  }
  return FunctionOrder->Sorted;
}

bool Session::synchronizeFunctions() {
  if (Img.Arch != Arch::SBF) {
    // Native function discovery lives in the pipeline, not in the loader.
    // Publish its accepted functions after either explicit or lazy analysis,
    // without making metadata/function-list queries run the whole pipeline.
    if (Img.Arch == Arch::EVM || !PipeRan || !PipeResult.Success ||
        NativeFunctionsSynchronized)
      return true;
    // Where a lifted function's size stops: the start of another the list
    // or this run holds.
    std::vector<va_t> Entries;
    const auto sizeOf = [&](const LowFunc &Recovered) {
      if (Recovered.SizeFromBlocks && Entries.empty()) {
        for (const FuncInfo &Listed : Functions)
          Entries.push_back(Listed.Entry);
        for (const LowFunc &Function : PipeResult.LowFuncs)
          Entries.push_back(Function.Entry);
        llvm::sort(Entries);
      }
      return listedFunctionSize(Recovered, Entries);
    };
    const auto PublishRecoveredSize = [&](FuncInfo &Listed,
                                          const LowFunc &Recovered) {
      // Discovery publishes entries without extents. Once a complete lift
      // supplies one, every SDK consumer must see it regardless of call order,
      // and a rebuild of the list gives it again (RecoveredSizes).  Keep
      // nonzero loader/debug/user extents authoritative.
      if (Listed.Size == 0 && Recovered.OriginalSize != 0) {
        Listed.Size = sizeOf(Recovered);
        RecoveredSizes[Listed.Entry] = Listed.Size;
        const auto PreviousRevision = FunctionListRevision;
        functionListChanged();
        // An extent changes neither names nor their positions in the list.
        // Preserve current name indexes; all their other input guards still
        // apply, and additions or renames advance the revision normally.
        if (NameIndex && NameIndex->Revision == PreviousRevision)
          NameIndex->Revision = FunctionListRevision;
        if (NamesDerivedFrom && NamesDerivedFrom->Revision == PreviousRevision)
          NamesDerivedFrom->Revision = FunctionListRevision;
        if (EntryIndex && EntryIndex->Revision == PreviousRevision)
          EntryIndex->Revision = FunctionListRevision;
        if (FunctionOrder && FunctionOrder->Revision == PreviousRevision)
          FunctionOrder->Revision = FunctionListRevision;
      }
    };
    // A selected run lifts functions the list, kept in address order,
    // already holds: find those there instead of indexing and sorting a list
    // of tens of thousands after every run.
    if (functionsInAddressOrder() &&
        llvm::all_of(PipeResult.LowFuncs, [&](const LowFunc &Function) {
          if (isDeletedFunction(Function.Entry))
            return true;
          const auto Found =
              llvm::partition_point(Functions, [&](const FuncInfo &F) {
                return F.Entry < Function.Entry;
              });
          if (Found == Functions.end() || Found->Entry != Function.Entry)
            return false;
          PublishRecoveredSize(*Found, Function);
          return true;
        })) {
      NativeFunctionsSynchronized = true;
      refreshFunctionNames();
      return true;
    }
    // The list then holds what the image's own tables do not.
    ListInputs.reset();
    llvm::DenseMap<va_t, size_t> FunctionIndices;
    FunctionIndices.reserve(Functions.size() + PipeResult.LowFuncs.size());
    for (size_t Index = 0; Index < Functions.size(); ++Index)
      FunctionIndices.try_emplace(Functions[Index].Entry, Index);
    std::map<va_t, llvm::StringRef> NewNames;
    for (const LowFunc &Function : PipeResult.LowFuncs)
      if (!isDeletedFunction(Function.Entry) &&
          !FunctionIndices.contains(Function.Entry))
        NewNames.try_emplace(Function.Entry, Function.Name);
    const auto Origins = recoveredFunctionNameOrigins(Img, NewNames);
    for (const LowFunc &Function : PipeResult.LowFuncs) {
      if (isDeletedFunction(Function.Entry))
        continue;
      const auto [Index, Added] =
          FunctionIndices.try_emplace(Function.Entry, Functions.size());
      if (!Added) {
        PublishRecoveredSize(Functions[Index->second], Function);
        continue;
      }
      // Existing loader/debug names and known sizes remain authoritative. A
      // saved rename can precede discovery when reopening a stripped image.
      OriginalNames.try_emplace(Function.Entry, Function.Name);
      const auto Rename = Renames.find(Function.Entry);
      const NameOrigin Origin = Origins.at(Function.Entry);
      Functions.push_back(
          {Function.Entry, sizeOf(Function),
           Rename == Renames.end() ? Function.Name : Rename->second,
           Rename == Renames.end() ? Origin : NameOrigin::User, Function.Name,
           Origin});
    }
    std::stable_sort(Functions.begin(), Functions.end(),
                     [](const FuncInfo &Left, const FuncInfo &Right) {
                       return Left.Entry < Right.Entry;
                     });
    functionListChanged();
    NativeFunctionsSynchronized = true;
    refreshFunctionNames();
    return true;
  }
  if (SBFFunctionsSynchronized)
    return true;
  if (!ensurePipeline() || !PipeResult.SBF)
    return false;

  resetFunctionsFromImage();
  // The program's functions and sizes replace what the image's tables state.
  ListInputs.reset();

  const sbf::SBFProgram &Program = *PipeResult.SBF;
  const sbf::FunctionBodyIndex FunctionBodies(Program);
  const sbf::FunctionBodyIndex::ByteSizeBatch FunctionSizes =
      FunctionBodies.byteSizes(sbf::kFunctionBodyBatchBlockVisitBudget);
  llvm::DenseMap<va_t, size_t> FunctionIndices;
  FunctionIndices.reserve(Functions.size() + Program.High.Functions.size());
  for (size_t FunctionID = 0; FunctionID < Functions.size(); ++FunctionID)
    FunctionIndices.try_emplace(Functions[FunctionID].Entry, FunctionID);

  for (size_t SBFID = 0; SBFID < Program.High.Functions.size(); ++SBFID) {
    const sbf::Function &Function = Program.High.Functions[SBFID];
    const uint64_t Size = FunctionSizes.Bytes[SBFID];
    size_t FunctionID = 0;
    if (auto Existing = FunctionIndices.find(Function.Address);
        Existing != FunctionIndices.end()) {
      FunctionID = Existing->second;
      // SBF semantic reachability, not attacker-controlled ELF st_size, is the
      // public function-size authority. A budget-exhausted batch is explicitly
      // unknown and therefore overwrites any untrusted symbol size with zero.
      Functions[FunctionID].Size = FunctionSizes.Exact.test(SBFID) ? Size : 0;
    } else {
      FunctionID = Functions.size();
      Functions.push_back({Function.Address,
                           FunctionSizes.Exact.test(SBFID) ? Size : 0,
                           Function.Name, NameOrigin::Analysis, Function.Name,
                           NameOrigin::Analysis});
      FunctionIndices.try_emplace(Function.Address, FunctionID);
    }
    OriginalNames.try_emplace(Function.Address, Function.Name);
    if (auto Rename = Renames.find(Function.Address); Rename != Renames.end()) {
      Functions[FunctionID].Name = Rename->second;
      Functions[FunctionID].Origin = NameOrigin::User;
    }
  }
  std::sort(Functions.begin(), Functions.end(),
            [](const FuncInfo &Left, const FuncInfo &Right) {
              return Left.Entry < Right.Entry;
            });
  functionListChanged();
  SBFFunctionsSynchronized = true;
  return true;
}

} // namespace neverd::sdk

// ===--------------------------------------------------------------------===//
// PipelineRunner implementation (shared by high-level C API functions)
// ===--------------------------------------------------------------------===//

bool PipelineRunner::load(const char *InputPath, std::string &Err,
                          const Session *Policy) {
  if (!InputPath || InputPath[0] == '\0') {
    Err = "input path is empty";
    return false;
  }
  auto Path = std::filesystem::u8path(InputPath);
  if (!std::filesystem::exists(Path)) {
    Err = "file not found: " + pathToUTF8(Path);
    return false;
  }
  BinaryLoadOptions LoadOpts;
  if (Policy) {
    LoadOpts.OnlyFunctionEntries = Policy->OnlyFunctionEntries;
    LoadOpts.ARMFunctionModes = Policy->ARMFunctionModes;
    LoadOpts.ReadStaticSymbols = Policy->PackedProject
                                     ? Policy->LoadedStaticSymbols
                                     : Policy->ReadsStaticSymbols;
    DbgRequest =
        Policy->PackedProject ? Policy->LoadedDbgRequest : Policy->DbgRequest;
  }
  auto Choice = sessionLoadOptions(Policy, Path);
  if (!Choice) {
    Err = llvm::toString(Choice.takeError());
    return false;
  }
  LoadOpts.Choice = *Choice;
  if (auto Unsettled = settleBinaryFileProcessor(Path, LoadOpts.Choice)) {
    Err = llvm::toString(std::move(Unsettled));
    return false;
  }
  auto ImgOrErr = loadBinary(Path, LoadOpts);
  if (!ImgOrErr) {
    llvm::handleAllErrors(
        ImgOrErr.takeError(),
        [&](const llvm::ErrorInfoBase &E) { Err = E.message(); });
    return false;
  }
  Img = std::move(*ImgOrErr);
  settleBinaryFilePlatform(Img, LoadOpts.Choice);
  // Analysis of the session's input reads what its user states, as the
  // function edits the options carry.
  if (Policy)
    Img.UserNoReturn = Policy->Img.UserNoReturn;

  auto Found = loadDebugInfo(Path, Img, DbgRequest);
  if (!Found.Error.empty()) {
    Err = Found.Error;
    return false;
  }
  applyDebugInfo(Img, Found);
  DbgKind = Found.Kind;
  Dbg = std::move(Found.Context);
  return true;
}

bool PipelineRunner::loadAnalysis(const char *InputPath, std::string &Err,
                                  const Session *Policy) {
  if (!load(InputPath, Err, Policy))
    return false;
  if (Policy && Policy->Loaded && !Policy->AnalysisSections.empty()) {
    std::error_code EC;
    if (std::filesystem::equivalent(std::filesystem::u8path(InputPath),
                                    Policy->FilePath, EC) &&
        !EC)
      Img = Policy->Img;
  }
  return true;
}

bool PipelineRunner::run(PipelineOptions Opts, std::string &Err,
                         DebugContext *Debug) {
  Pipeline ThePipeline;
  Result = ThePipeline.run(Img, LLVMCtx, Opts, Debug ? Debug : Dbg.get());
  if (!Result.Success) {
    Err = Result.Error.empty() ? "pipeline failed" : Result.Error;
    return false;
  }
  return true;
}

// ===--------------------------------------------------------------------===//
// Session lifecycle
// ===--------------------------------------------------------------------===//

neverd_session_t neverd_session_create(void) { return new Session(); }

int neverd_session_set_analysis_cache_limit(neverd_session_t Sess,
                                            size_t Bytes) {
  auto *S = toSession(Sess);
  if (!S)
    return 0;
  S->clearError();
  if (S->Loaded) {
    S->setError("Set the analysis cache limit before loading an image");
    return 0;
  }
  if (Bytes && Bytes < kMinAnalysisCacheLimit) {
    S->setError("Analysis cache limit must be zero or at least 1 MiB");
    return 0;
  }
  S->AnalysisCache.setRetentionLimit(Bytes);
  return 1;
}

void neverd_session_destroy(neverd_session_t Sess) {
  auto *S = toSession(Sess);
  if (!S)
    return;
  S->PM.termAll();
  delete S;
}

namespace {
int finishSessionLoad(neverd_session_t Sess, Session &S, BinaryImage Image,
                      std::filesystem::path Path,
                      std::filesystem::path SanitizeSourcePath,
                      std::optional<uint64_t> MemoryBytes = std::nullopt,
                      std::string NativeProvenance = {},
                      const LoadProgress *ProgressOverride = nullptr,
                      std::shared_ptr<ProjectInput> PackedProject = {},
                      const ProjectLoadSettings *ProjectSettings = nullptr,
                      std::shared_ptr<ProcessorImage> Processor = {}) {
  const auto &Progress =
      ProgressOverride ? *ProgressOverride : S.LoadProgressCb;
  // Prepare the complete replacement before changing the current image, its
  // analysis, or the user's edits. An authoritative debug-file failure must
  // leave a previously loaded session usable.
  Progress.report("image", 1, 1, "binary parsed");
  DebugInfoResult Found;
  if (!MemoryBytes && !Processor)
    Found = loadDebugInfo(
        Path, Image, ProjectSettings ? ProjectSettings->Debug : S.DbgRequest,
        Progress);
  if (ProjectSettings)
    checkProjectDebugFiles(*ProjectSettings, Progress);
  Progress.check();
  if (!Found.Error.empty()) {
    S.setError(Found.Error);
    return 0;
  }
  Progress.report("debug-apply", 0, 1);
  applyDebugInfo(Image, Found);
  Progress.report("debug-apply", 1, 1);
  // Reuse the sidecar APIs' semantic readers on an unpublished state. Moving
  // the image avoids a second binary allocation; malformed packed edits leave
  // the caller's existing image and annotations untouched.
  std::unique_ptr<Session> ProjectState;
  if (PackedProject) {
    ProjectState = std::make_unique<Session>();
    auto &Next = *ProjectState;
    Next.Img = std::move(Image);
    Next.Processor = Processor;
    Next.Dbg = std::move(Found.Context);
    Next.FilePath = Path;
    Next.Loaded = true;
    Next.resetFunctionsFromImage();
    if (!Processor && Next.Img.Arch != Arch::EVM &&
        Next.Img.Arch != Arch::SBF && !Next.Dec.init(Next.Img)) {
      S.setError("failed to init decoder for project input");
      return 0;
    }
    const std::pair<const char *, int (*)(neverd_session_t)> Readers[] = {
        {"annotations", neverd_annotations_load},
        {"renames", neverd_renames_load},
        {"functions", neverd_functions_load},
        {"items", neverd_items_load},
        {"patches", neverd_byte_patches_load},
        {"operands", neverd_operand_formats_load},
        {"types", neverd_type_declarations_load},
        {"type libraries", neverd_type_libraries_load}};
    size_t Done = 0;
    for (const auto &[Name, Read] : Readers) {
      Progress.report("project-apply", Done, std::size(Readers), Name);
      if (Read(&Next) != 0) {
        S.setError(std::string("NDDB: cannot load saved ") + Name +
                   (Next.LastError.empty() ? "" : ": " + Next.LastError));
        return 0;
      }
      ++Done;
    }
    Progress.report("project-apply", Done, Done);
    Image = std::move(Next.Img);
    Found.Context = std::move(Next.Dbg);
  }
  // Byte edits are executable input, so malformed replay must fail before
  // publishing even for an unpacked project. Other sidecars retain their
  // existing independent load behavior.
  std::unique_ptr<Session> PatchState;
  if (!MemoryBytes && !ProjectState) {
    PatchState = std::make_unique<Session>();
    PatchState->Img = std::move(Image);
    PatchState->Processor = Processor;
    PatchState->FilePath = Path;
    PatchState->Loaded = true;
    if (neverd_byte_patches_load(PatchState.get()) != 0) {
      S.setError("cannot load saved byte patches: " + PatchState->LastError);
      return 0;
    }
    Image = std::move(PatchState->Img);
  }
  Progress.report("ready", 1, 1, "");

  // Decoder::init retains its existing state on failure, so it is the final
  // preparation step before publishing the replacement.
  if (!Processor && Image.Arch != Arch::EVM && Image.Arch != Arch::SBF &&
      !S.Dec.init(Image)) {
    S.setError("failed to init decoder for arch");
    return 0;
  }

  // Dispose analysis while the image/debug objects it was built from still
  // exist. clearPipeline also releases LLVM modules before their context.
  S.clearPipeline();
  S.imageChanged();
  S.OnlyFunctionEntries = S.RestrictedFunctionEntries;
  auto PreviousProject = std::move(S.PackedProject);
  S.Img = std::move(Image);
  S.Processor = std::move(Processor);
  if (S.Processor)
    S.Dec.reset();
  auto *SavedPatches = ProjectState ? ProjectState.get() : PatchState.get();
  S.BytePatches = SavedPatches ? std::move(SavedPatches->BytePatches)
                               : patch::PatchOverlay();
  S.BytePatchesSavedDigest =
      SavedPatches ? SavedPatches->BytePatchesSavedDigest : std::nullopt;
  S.PatchInput = SavedPatches ? std::move(SavedPatches->PatchInput)
                              : std::optional<patch::InputFile>();
  S.AnalysisSections = {};
  S.ExceptionHandlersSettled = false;
  S.FilePath = std::move(Path);
  S.SanitizeSourcePath = std::move(SanitizeSourcePath);
  S.MemoryInputBytes = MemoryBytes;
  S.WebNativeProvenance = std::move(NativeProvenance);
  S.Dbg = std::move(Found.Context);
  S.DbgKind = Found.Kind;
  S.DbgPath = std::move(Found.Path);
  S.DbgFiles = std::move(Found.Files);
  S.LoadedDbgRequest = ProjectSettings ? ProjectSettings->Debug : S.DbgRequest;
  S.PackedProject = std::move(PackedProject);
  S.LoadedStaticSymbols = ProjectSettings ? ProjectSettings->ReadStaticSymbols
                                          : S.ReadsStaticSymbols;
  // neverd_session_load() says so once the load is its own.
  S.ReadFromFile = false;
  S.SplitBTFKernel.clear();
  S.dropLocalTypes();
  S.Loaded = true;
  S.LastPatch = {};
  S.LastSourcePatchReport.clear();
  S.Annotations.clear();
  S.Renames.clear();
  S.FunctionEdits.clear();
  S.FunctionAttributeEdits.clear();
  S.DataItems.clear();
  S.ImmediateIndex = {};
  S.OperandFormats.clear();
  S.TypeDeclarations.clear();
  S.TypeLibraryChoice = {};
  S.SigDB.clear();
  S.DiscoveredFunctions.reset();
  S.ProgramMainFound.reset();
  S.forgetImageStrings();
  S.EmbeddedELFObjects.reset();
  if (ProjectState) {
    S.Annotations = std::move(ProjectState->Annotations);
    S.Renames = std::move(ProjectState->Renames);
    S.FunctionEdits = std::move(ProjectState->FunctionEdits);
    S.FunctionAttributeEdits = std::move(ProjectState->FunctionAttributeEdits);
    S.DataItems = std::move(ProjectState->DataItems);
    S.OperandFormats = std::move(ProjectState->OperandFormats);
    S.TypeDeclarations = std::move(ProjectState->TypeDeclarations);
    S.TypeLibraryChoice = std::move(ProjectState->TypeLibraryChoice);
  }
  S.resetFunctionsFromImage();
  // The previous image's discovery, if it has finished, is not this one's.
  S.retireStaleDiscovery();

  if (!MemoryBytes && !ProjectState) {
    neverd_annotations_load(Sess);
    neverd_renames_load(Sess);
    neverd_functions_load(Sess);
    neverd_items_load(Sess);
    neverd_operand_formats_load(Sess);
    neverd_type_declarations_load(Sess);
    neverd_type_libraries_load(Sess);
  }

  return 1;
}
} // namespace

const char *neverd_identify_json(const char *Path) {
  llvm::json::Array Rows;
  llvm::json::Object Root;
  std::error_code EC;
  const auto Input = std::filesystem::u8path(Path ? Path : "");
  if (!Path || !std::filesystem::is_regular_file(Input, EC)) {
    Root["rows"] = std::move(Rows);
    Root["error"] =
        jsonSafeText(std::string("not a regular file: ") + (Path ? Path : ""));
    return dupStr(jsonToString(llvm::json::Value(std::move(Root))));
  }
  for (const LoadCandidate &Row : identifyFile(Input)) {
    llvm::json::Object Entry{{"loader", getLoadRowLoader(Row.Row)},
                             {"text", jsonSafeText(Row.Description)},
                             {"processor", Row.TheArch == Arch::Unknown
                                               ? std::string()
                                               : getArchName(Row.TheArch)},
                             {"bits", Row.Bits},
                             {"endian", Row.BigEndian ? "big" : "little"},
                             {"loadable", Row.Loadable},
                             {"by_name", Row.ByName}};
    if (!Row.Reason.empty())
      Entry["reason"] = jsonSafeText(Row.Reason);
    // The slice of a universal file, which load options name to read it.
    if (!Row.MachOSlice.empty())
      Entry[macho_loader::kSliceKey] = jsonSafeText(Row.MachOSlice);
    if (Row.PreferredSlice)
      Entry["preferred"] = true;
    // The member of a static library, which load options name to read it.
    if (!Row.ArchiveMember.empty())
      Entry[archive::kMemberKey] = jsonSafeText(Row.ArchiveMember);
    // The view of a hybrid PE image, which load options name to read it.
    if (!Row.HybridView.empty())
      Entry[coff_loader::kHybridViewKey] = Row.HybridView;
    // What a headerless file's bytes show of the processor they hold code
    // for, and the processor a load reads them as unasked.
    if (Row.ISA) {
      llvm::json::Array Guesses;
      for (const ISAGuess &Guess : Row.ISA->Guesses)
        Guesses.push_back(llvm::json::Object{{"isa", Guess.ISA},
                                             {"name", Guess.Name},
                                             {"processor", Guess.Processor},
                                             {"share", Guess.Share}});
      Entry["guesses"] = std::move(Guesses);
      Entry["code_share"] = Row.ISA->CodeShare;
      Entry["status"] = Row.ISA->outcomeName();
      Entry["code_unit"] = Row.ISA->CodeUnit;
      Entry["code_offset"] = Row.ISA->CodeOffset;
      if (Row.ISA->WideShare)
        Entry["wide_share"] = *Row.ISA->WideShare;
      Entry["detected"] = Row.ISA->detectedProcessor();
      Entry["evidence"] = Row.ISA->describe();
      if (const auto &Print = Row.ISA->Fingerprint)
        Entry["fingerprint"] =
            llvm::json::Object{{"name", Print->Name},
                               {"processor", Print->Processor},
                               {"entry", vaHex(Print->Entry)},
                               {"base", vaHex(Print->Base)}};
    }
    Rows.push_back(std::move(Entry));
  }
  Root["rows"] = std::move(Rows);
  return dupStr(jsonToString(llvm::json::Value(std::move(Root))));
}

namespace {
/// Why a local copy of a PDB does not load, in the C API.
constexpr llvm::StringLiteral MismatchedPDB("mismatch");
constexpr llvm::StringLiteral UnreadablePDB("unreadable");
} // namespace

const char *neverd_pdb_reference_json(const char *Path,
                                      const char *SearchPath) {
  llvm::json::Object Root;
  const auto Answer = [&] {
    return dupStr(jsonToString(llvm::json::Value(std::move(Root))));
  };
  Root["pdb"] = nullptr;
  const auto Input = std::filesystem::u8path(Path ? Path : "");
  auto Buffer = llvm::MemoryBuffer::getFile(pathToUTF8(Input), /*IsText=*/false,
                                            /*RequiresNullTerminator=*/false);
  if (!Buffer) {
    Root["error"] = jsonSafeText("cannot read " + pathToUTF8(Input) + ": " +
                                 Buffer.getError().message());
    return Answer();
  }
  // The debug directory alone says which PDB the image names; reading it
  // costs no load of the image.
  auto Object = llvm::object::createBinary((*Buffer)->getMemBufferRef());
  if (!Object) {
    llvm::consumeError(Object.takeError());
    return Answer();
  }
  const auto *COFF =
      llvm::dyn_cast<llvm::object::COFFObjectFile>(Object->get());
  if (!COFF)
    return Answer();
  BinaryImage Image;
  Image.Format = BinaryFormat::COFF;
  coff_loader::parseDebugDirectory(*COFF, Image);
  const auto Request = pdbSymbolRequest(Image);
  if (!Request)
    return Answer();

  const PDBBuildIdentity &Expected = *Image.DynInfo.CodeViewPDBIdentity;
  const SymbolPath Search = symbolPath(
      SearchPath ? std::optional<std::string>(SearchPath) : std::nullopt);
  llvm::json::Value Found = nullptr;
  llvm::json::Array Rejected;
  for (const PDBCandidate &Candidate : pdbCandidates(Input, Image, Search)) {
    std::error_code EC;
    if (!std::filesystem::is_regular_file(Candidate.Path, EC))
      continue;
    // A frontend keeps the path it loads, so it must not depend on the
    // working directory the input was named against.
    llvm::json::Object Copy{
        {"path", pathToUTF8(std::filesystem::absolute(Candidate.Path, EC))},
        {"location", pdbLocationName(Candidate.Location)}};
    auto Identity = readPDBBuildIdentity(Candidate.Path);
    if (Identity && *Identity == Expected) {
      Found = std::move(Copy);
      break;
    }
    Copy["reason"] = Identity ? MismatchedPDB : UnreadablePDB;
    if (!Identity)
      Copy["detail"] = jsonSafeText(llvm::toString(Identity.takeError()));
    Rejected.push_back(std::move(Copy));
  }
  llvm::json::Array Servers;
  for (const SymbolServer &Server : Search.Servers)
    if (!Server.Cache.empty())
      Servers.push_back(llvm::json::Object{
          {"url", jsonSafeText(symbolServerURL(Server, *Request))},
          {"path", pathToUTF8(symbolStorePath(Server.Cache, *Request))}});
  Root["pdb"] =
      llvm::json::Object{{"file", Request->FileName},
                         {"key", Request->Key},
                         {"recorded", jsonSafeText(Image.DynInfo.PDBPath)},
                         {"found", std::move(Found)},
                         {"rejected", std::move(Rejected)},
                         {"servers", std::move(Servers)}};
  return Answer();
}

const char *neverd_dwarf_reference_json(const char *Path) {
  llvm::json::Object Root;
  const auto Answer = [&] {
    return dupStr(jsonToString(llvm::json::Value(std::move(Root))));
  };
  Root["dwarf"] = nullptr;
  const auto Input = std::filesystem::u8path(Path ? Path : "");
  auto Buffer = llvm::MemoryBuffer::getFile(pathToUTF8(Input), /*IsText=*/false,
                                            /*RequiresNullTerminator=*/false);
  if (!Buffer) {
    Root["error"] = jsonSafeText("cannot read " + pathToUTF8(Input) + ": " +
                                 Buffer.getError().message());
    return Answer();
  }
  // The magic says the format; an SBF program is ELF, but discovery reads no
  // debug information for it.
  const BinaryFormat Format =
      magicToFormat(llvm::identify_magic((*Buffer)->getBuffer()));
  const llvm::ArrayRef<uint8_t> Bytes(
      reinterpret_cast<const uint8_t *>((*Buffer)->getBufferStart()),
      (*Buffer)->getBufferSize());
  bool SupportedSBF = false;
  if (Format == BinaryFormat::ELF && isSBFELF(Bytes, SupportedSBF) &&
      !searchesDebugInfo(Arch::SBF))
    return Answer();
  std::vector<uint8_t> Payload;
  if (Format != BinaryFormat::ELF && Format != BinaryFormat::MachO &&
      LinuxBootLoader::recognizes(Bytes))
    Payload = LinuxBootLoader::elfPayload(Bytes);
  const auto Source = Payload.empty()
                          ? findDWARF(Input, Format)
                          : findDWARF(Input, BinaryFormat::ELF, Payload);
  if (!Source)
    return Answer();
  // A frontend keeps the path it shows, so it must not depend on the working
  // directory the input was named against.
  std::error_code EC;
  Root["dwarf"] = llvm::json::Object{
      {"path", pathToUTF8(std::filesystem::absolute(Source->Path, EC))},
      {"location", dwarfLocationName(Source->Location)}};
  return Answer();
}

const char *neverd_symbol_table_reference_json(const char *Path) {
  // Enough of the table's names to tell planted ones by, for a question.
  llvm::json::Object Root;
  const auto Answer = [&] {
    return dupStr(jsonToString(llvm::json::Value(std::move(Root))));
  };
  Root["symbols"] = nullptr;
  auto Found = findStaticSymbolTable(std::filesystem::u8path(Path ? Path : ""),
                                     kDebugFileSampleNames);
  if (!Found) {
    Root["error"] = jsonSafeText(llvm::toString(Found.takeError()));
    return Answer();
  }
  if (!*Found)
    return Answer();
  llvm::json::Array Names;
  for (const auto &Name : (*Found)->Names)
    Names.push_back(jsonSafeText(Name));
  Root["symbols"] = llvm::json::Object{{"table", (*Found)->Table},
                                       {"count", (*Found)->Count},
                                       {"names", std::move(Names)}};
  return Answer();
}

int neverd::sdk::loadNativeSnapshotSession(neverd_session_t Sess,
                                           BinaryImage Image,
                                           uint64_t InputBytes,
                                           std::string Provenance) {
  auto *S = toSession(Sess);
  if (!S || S->Loaded || Image.Raw.size() != InputBytes || Provenance.empty())
    return 0;
  return finishSessionLoad(Sess, *S, std::move(Image), {}, {}, InputBytes,
                           std::move(Provenance));
}

int neverd_session_load(neverd_session_t Sess, const char *Path) {
  return neverd_session_load_cancellable(Sess, Path, nullptr, nullptr);
}

int neverd_session_load_cancellable(neverd_session_t Sess, const char *Path,
                                    neverd_cancel_probe_fn Cancelled,
                                    void *UserData) {
  auto *S = toSession(Sess);
  if (!S)
    return 0;
  NativePhaseTrace Trace(NativePhaseTrace::Phase::SessionLoad);
  S->clearError();
  struct StopState {
    neverd_cancel_probe_fn Probe;
    void *User;
    std::atomic<bool> Requested{false};
    static int check(void *Context) {
      auto &State = *static_cast<StopState *>(Context);
      if (State.Requested.load(std::memory_order_relaxed))
        return 1;
      if (State.Probe && State.Probe(State.User)) {
        State.Requested.store(true, std::memory_order_relaxed);
        return 1;
      }
      return 0;
    }
  } Stop{Cancelled, UserData};
  LoadProgress Progress = S->LoadProgressCb;
  Progress.Stop = Cancelled ? StopState::check : nullptr;
  Progress.StopUser = &Stop;
  try {
    Progress.check();

    if (!Path || Path[0] == '\0') {
      S->setError("input path is empty");
      Trace.finish(false);
      return 0;
    }
    auto P = std::filesystem::u8path(Path);
    if (!std::filesystem::exists(P)) {
      S->setError(std::string("file not found: ") + Path);
      Trace.finish(false);
      return 0;
    }

    auto PackedProject = prepareProjectInput(P, Progress);
    // A caller may reload session_file_path(). Keep the extracted files alive
    // when that path belongs to the current project, including symlink aliases.
    if (!PackedProject && S->PackedProject &&
        std::filesystem::equivalent(P, S->PackedProject->Input))
      PackedProject = S->PackedProject;
    if (PackedProject)
      P = PackedProject->Input;
    std::optional<ProjectLoadSettings> ProjectSettings;
    if (PackedProject)
      ProjectSettings = projectLoadSettings(*PackedProject, S->DbgRequest,
                                            S->ReadsStaticSymbols, Progress);

    // Capture a separate absolute, symlink-free source locator at the trusted
    // load boundary.  Keep P unchanged: FilePath is an older public contract
    // used by sidecar discovery and must preserve the caller's spelling.
    std::error_code CanonicalError;
    std::filesystem::path SanitizeSourcePath =
        std::filesystem::canonical(P, CanonicalError);
    if (CanonicalError) {
      S->setError("cannot canonicalize input path: " +
                  CanonicalError.message());
      Trace.finish(false);
      return 0;
    }

    Progress.report("image", 0, 1, "reading binary");
    BinaryLoadOptions LoadOpts;
    LoadOpts.Progress = Progress;
    LoadOpts.OnlyFunctionEntries = S->RestrictedFunctionEntries;
    LoadOpts.ARMFunctionModes = S->ARMFunctionModes;
    LoadOpts.ReadStaticSymbols = ProjectSettings
                                     ? ProjectSettings->ReadStaticSymbols
                                     : S->ReadsStaticSymbols;
    // A project an older NeverD kept as files beside the input moves into its
    // folder, where the rest of the C API and the workbench read it.
    project_files::migrate(P);
    auto Choice = sessionLoadOptions(S, P);
    if (!Choice) {
      S->setError(llvm::toString(Choice.takeError()));
      Trace.finish(false);
      return 0;
    }
    LoadOpts.Choice = *Choice;
    if (auto Unsettled = settleBinaryFileProcessor(P, LoadOpts.Choice)) {
      S->setError(llvm::toString(std::move(Unsettled)));
      Trace.finish(false);
      return 0;
    }
    std::shared_ptr<ProcessorImage> Processor;
    auto ImgOrErr = Choice->ProcessorPlugin.empty()
                        ? loadBinary(P, LoadOpts)
                        : loadProcessorImage(*S, P, *Choice, Processor);
    if (!ImgOrErr) {
      std::string Err;
      llvm::raw_string_ostream OS(Err);
      logAllUnhandledErrors(ImgOrErr.takeError(), OS);
      Progress.check();
      S->setError(Err);
      Trace.finish(false);
      return 0;
    }
    Progress.report("platform", 0, 1);
    settleBinaryFilePlatform(*ImgOrErr, LoadOpts.Choice);
    Progress.report("platform", 1, 1);
    const int Result = finishSessionLoad(
        Sess, *S, std::move(*ImgOrErr), std::move(P),
        std::move(SanitizeSourcePath), std::nullopt, {}, &Progress,
        std::move(PackedProject), ProjectSettings ? &*ProjectSettings : nullptr,
        std::move(Processor));
    if (Result) {
      S->LoadedChoice = LoadOpts.Choice;
      // A member chosen by its position or id, or the only object read
      // unasked, is kept by the key the library's rows name it by.
      if (!S->Img.ArchiveMember.empty())
        S->LoadedChoice.ArchiveMember = {S->Img.ArchiveMember, std::nullopt};
      S->ReadFromFile = true;
    }
    Trace.finish(Result != 0);
    return Result;
  } catch (const LoadCancelled &) {
    S->setError(LoadCancelled::Message);
    Trace.finish(false);
    return -2;
  } catch (const project_database::Error &Error) {
    S->setError(Error.what());
    Trace.finish(false);
    return 0;
  } catch (const std::filesystem::filesystem_error &Error) {
    S->setError(Error.what());
    Trace.finish(false);
    return 0;
  }
}

int neverd::sdk::loadNativeMobileSession(neverd_session_t Sess,
                                         const char *UTF8Path,
                                         NativeMobileMetadataObserver Observer,
                                         void *Context) {
  auto *S = toSession(Sess);
  if (!S)
    return 0;
  NativePhaseTrace Trace(NativePhaseTrace::Phase::SessionLoad);
  S->clearError();
  if (!UTF8Path || !*UTF8Path || !Observer) {
    S->setError(!UTF8Path || !*UTF8Path
                    ? "input path is empty"
                    : "mobile metadata observer is missing");
    Trace.finish(false);
    return 0;
  }
  auto Path = std::filesystem::u8path(UTF8Path);
  if (!std::filesystem::exists(Path)) {
    S->setError(std::string("file not found: ") + UTF8Path);
    Trace.finish(false);
    return 0;
  }
  std::error_code Error;
  auto Canonical = std::filesystem::canonical(Path, Error);
  if (Error) {
    S->setError("cannot canonicalize input path: " + Error.message());
    Trace.finish(false);
    return 0;
  }
  MachOLoader Loader;
  Loader.setReadsStaticSymbols(S->ReadsStaticSymbols);
  auto Image = Loader.load(Path);
  if (!Image) {
    S->setError("invalid selected Mach-O: " +
                llvm::toString(Image.takeError()));
    Trace.finish(false);
    return 0;
  }
  Observer(*Image, Context);
  normalizeBinaryMetadata(*Image);
  const int Result = finishSessionLoad(Sess, *S, std::move(*Image),
                                       std::move(Path), std::move(Canonical));
  Trace.finish(Result != 0);
  return Result;
}

int neverd_session_is_loaded(neverd_session_t Sess) {
  return toSession(Sess)->Loaded ? 1 : 0;
}

// ===--------------------------------------------------------------------===//
// Debug information
// ===--------------------------------------------------------------------===//

void neverd_session_set_pdb_path(neverd_session_t Sess, const char *Path) {
  (void)neverd_session_set_pdb_path_ex(Sess, Path, 0);
}

int neverd_session_set_pdb_path_ex(neverd_session_t Sess, const char *Path,
                                   int UseWithoutIdentity) {
  auto *S = toSession(Sess);
  if (!S)
    return 0;
  S->clearError();
  if (UseWithoutIdentity != 0 && UseWithoutIdentity != 1) {
    S->setError("UseWithoutIdentity must be 0 or 1");
    return 0;
  }
  S->DbgRequest.PDBPath = Path ? std::filesystem::u8path(Path) : "";
  // Only a named PDB carries the user's choice; discovery stays strict.
  S->DbgRequest.AllowMissingPDBIdentity =
      UseWithoutIdentity == 1 && !S->DbgRequest.PDBPath.empty();
  return 1;
}

const char *neverd_session_inspect_pdb_json(neverd_session_t Sess,
                                            const char *Path) {
  auto *S = toSession(Sess);
  if (!S || !S->Loaded || !Path || !*Path) {
    if (S)
      S->setError("Load a PE image and select a PDB file first");
    return nullptr;
  }
  const auto PdbPath = std::filesystem::u8path(Path);
  auto Context = PDBDebugContext::inspect(PdbPath, S->Img, S->LoadProgressCb);
  if (!Context) {
    S->setError(llvm::toString(Context.takeError()));
    return nullptr;
  }
  llvm::json::Array Names;
  const bool Verified = (*Context)->hasAuthenticatedImageIdentity();
  size_t Count = 0;
  for (const FunctionSym &Function : (*Context)->allFunctions())
    if (!Function.Name.empty()) {
      ++Count;
      if (!Verified)
        Names.push_back(
            llvm::json::Object{{"address", vaHex(Function.Addr)},
                               {"name", jsonSafeText(Function.Name)},
                               {"function", true}});
    }
  for (const DataObjectSym &Object : (*Context)->allDataObjects())
    if (!Object.Name.empty()) {
      ++Count;
      if (!Verified)
        Names.push_back(llvm::json::Object{{"address", vaHex(Object.Addr)},
                                           {"name", jsonSafeText(Object.Name)},
                                           {"function", false}});
    }
  if (Count == 0) {
    S->setError("No usable symbol names in the selected PDB");
    return nullptr;
  }
  const auto Text = jsonToString(
      llvm::json::Object{{"verified", Verified},
                         {"path", pathToUTF8(PdbPath)},
                         {"name_count", static_cast<int64_t>(Count)},
                         {"names", std::move(Names)}});
  if (Text.size() >
      ::neverd::sdk::kNeverDCAPINeverdSessionInspectPdbJsonTextSizeLimit) {
    S->setError("PDB name import exceeds the 32 MiB response budget");
    return nullptr;
  }
  return dupStr(Text);
}

int neverd_session_load_pdb(neverd_session_t Sess, const char *Path) {
  return neverd_session_load_pdb_ex(Sess, Path, 0);
}

int neverd_session_load_pdb_ex(neverd_session_t Sess, const char *Path,
                               int UseWithoutIdentity) {
  auto *S = toSession(Sess);
  if (!S || !S->Loaded || !Path || !*Path) {
    if (S)
      S->setError("Load a PE image and select a PDB file first");
    return 0;
  }
  if (UseWithoutIdentity != 0 && UseWithoutIdentity != 1) {
    S->setError("UseWithoutIdentity must be 0 or 1");
    return 0;
  }
  // The PDB joins what the image was loaded with, and outranks its MAP.
  DebugInfoRequest Request = S->DbgRequest;
  Request.Enabled = true;
  Request.PDBPath = std::filesystem::u8path(Path);
  Request.AllowMissingPDBIdentity = UseWithoutIdentity == 1;
  std::error_code EC;
  const auto PdbSize = std::filesystem::file_size(Request.PDBPath, EC);
  if (EC) {
    S->setError("Cannot read the selected PDB: " + EC.message());
    return 0;
  }
  const auto PdbTime = std::filesystem::last_write_time(Request.PDBPath, EC);
  if (EC) {
    S->setError("Cannot read the selected PDB: " + EC.message());
    return 0;
  }
  const std::filesystem::path Selected = Request.PDBPath;
  return reloadDebugInformation(*S, std::move(Request), [&] {
    std::error_code EC;
    const auto CurrentSize = std::filesystem::file_size(Selected, EC);
    const auto CurrentTime = std::filesystem::last_write_time(Selected, EC);
    if (!EC && CurrentSize == PdbSize && CurrentTime == PdbTime)
      return true;
    S->setError("The selected PDB changed while loading; select it again");
    return false;
  });
}

void neverd_session_set_debug_info_enabled(neverd_session_t Sess, int Enabled) {
  if (auto *S = toSession(Sess))
    S->DbgRequest.Enabled = Enabled != 0;
}

void neverd_session_set_source_symbolic(neverd_session_t Sess, int Enabled) {
  if (auto *S = toSession(Sess))
    S->SourceSymbolic = Enabled != 0;
}

void neverd_session_set_pdb_search(neverd_session_t Sess, int Enabled) {
  if (auto *S = toSession(Sess))
    S->DbgRequest.SearchPDB = Enabled != 0;
}

void neverd_session_set_symbol_table(neverd_session_t Sess, int Enabled) {
  if (auto *S = toSession(Sess))
    S->ReadsStaticSymbols = Enabled != 0;
}

void neverd_session_set_dwarf_search(neverd_session_t Sess, int Enabled) {
  if (auto *S = toSession(Sess))
    S->DbgRequest.SearchDWARF = Enabled != 0;
}

void neverd_session_set_symbol_path(neverd_session_t Sess,
                                    const char *SymbolPath) {
  if (auto *S = toSession(Sess))
    S->DbgRequest.SymbolPath =
        SymbolPath ? std::optional<std::string>(SymbolPath) : std::nullopt;
}

void neverd_session_restrict_function(neverd_session_t Sess,
                                      neverd_va_t Entry) {
  auto *S = toSession(Sess);
  if (!S)
    return;
  std::set<va_t> Next;
  if (Entry)
    Next.insert(Entry);
  // A pipeline computed for another restriction must not answer queries for
  // this one.
  if (S->PipeRan && Next != S->OnlyFunctionEntries)
    S->invalidatePipeline();
  S->RestrictedFunctionEntries = Next;
  S->OnlyFunctionEntries = std::move(Next);
}

int neverd_session_set_arm_function_mode(neverd_session_t Sess,
                                         neverd_va_t Entry, int Mode) {
  auto *S = toSession(Sess);
  if (!S)
    return 0;
  S->clearError();
  switch (Mode) {
  case NEVERD_ARM_FUNCTION_MODE_CLEAR:
    S->ARMFunctionModes.erase(Entry);
    return 1;
  case NEVERD_ARM_FUNCTION_MODE_ARM:
    S->ARMFunctionModes[Entry] = InstructionMode::ARM;
    return 1;
  case NEVERD_ARM_FUNCTION_MODE_THUMB:
    S->ARMFunctionModes[Entry] = InstructionMode::Thumb;
    return 1;
  default:
    S->setError("ARM function mode must be CLEAR, ARM, or Thumb");
    return 0;
  }
}

neverd_va_t neverd_session_resolve_function_name_before_load(
    neverd_session_t Sess, const char *BinaryPath, const char *Name) {
  auto *S = toSession(Sess);
  if (!S || !BinaryPath || !*BinaryPath || !Name || !*Name ||
      !S->DbgRequest.Enabled || S->DbgRequest.PDBPath.empty())
    return 0;
  try {
    return resolvePDBPublicFunctionNameHint(std::filesystem::u8path(BinaryPath),
                                            S->DbgRequest.PDBPath, Name)
        .value_or(0);
  } catch (const std::exception &) {
    // An optional pre-load lookup never replaces normal load diagnostics.
    return 0;
  }
}

void neverd_session_set_load_progress(neverd_session_t Sess,
                                      neverd_load_progress_fn Fn,
                                      void *UserData) {
  if (auto *S = toSession(Sess)) {
    S->LoadProgressCb.Callback = Fn;
    S->LoadProgressCb.User = UserData;
  }
}

const char *neverd_session_debug_info_kind(neverd_session_t Sess) {
  auto *S = toSession(Sess);
  return dupStr(debugInfoKindName(S ? S->DbgKind : DebugInfoKind::None));
}

const char *neverd_session_debug_info_path(neverd_session_t Sess) {
  auto *S = toSession(Sess);
  return dupStr(S ? pathToUTF8(S->DbgPath) : std::string());
}

namespace {
void publishDiscovery(Session &S,
                      std::vector<std::pair<va_t, std::string>> Functions) {
  // Discovery can withdraw provisional entries or supersede the name of an
  // analyst-created entry. A current list of established entries can keep
  // its loader names and sizes and merge only the new entries.
  // A kernel's large kallsyms list can have a few provisional entries.
  // The detector returns entries in address order. If it kept each
  // guess, none can disappear when the session reconciles the list.
  const auto NeedsRebuild = [&](const Symbol &Sym) {
    if (!Sym.IsFunc || !Sym.IsBoundaryGuess)
      return false;
    if (!S.Img.AArch64LinuxKernel)
      return true;
    const auto It =
        llvm::lower_bound(Functions, Sym.Addr, [](const auto &F, va_t Address) {
          return F.first < Address;
        });
    return It == Functions.end() || It->first != Sym.Addr;
  };
  const bool ExtendList = S.functionListCurrent() && S.FunctionEdits.empty() &&
                          S.RecoveredSizes.empty() &&
                          llvm::none_of(S.Img.Symbols, NeedsRebuild);
  S.DiscoveredFunctions = std::move(Functions);
  // Discovery publishes entry facts, not new instruction bytes or relocation
  // inputs. Keep decoded widths for the inventory update, as navigation does,
  // while rebuilding names and retiring source from the previous catalog.
  S.forgetEmittedSources();
  if (ExtendList) {
    if (!S.appendDiscoveredFunctions())
      S.functionListChanged();
    S.ListInputs->Discovered = true;
    S.refreshFunctionNames();
    return;
  }
  S.ListInputs.reset();
  S.refreshFunctionList();
}

enum class DiscoveryJobState { Pending, Complete, Cancelled };

DiscoveryJobState
takeDiscoveryJob(Session &S, bool Wait,
                 const std::function<bool()> &Cancelled = {}) {
  if (!S.FunctionDiscovery)
    return DiscoveryJobState::Pending;
  bool Stop = false;
  for (;;) {
    if (Cancelled && Cancelled()) {
      Stop = true;
      S.FunctionDiscovery->Cancel->store(true, std::memory_order_relaxed);
    }
    if (S.FunctionDiscovery->Result.wait_for(std::chrono::milliseconds(
            Wait ? kFunctionDiscoveryPollMilliseconds : 0)) ==
        std::future_status::ready)
      break;
    if (!Wait)
      return DiscoveryJobState::Pending;
  }
  auto Job = std::move(*S.FunctionDiscovery);
  S.FunctionDiscovery.reset();
  if (Job.Revision != S.FunctionListRevision) {
    // The snapshot predates the current list, perhaps another image: neither
    // its functions nor its failure belong to this one, which runs again.
    try {
      (void)Job.Result.get();
    } catch (...) {
    }
    return Stop ? DiscoveryJobState::Cancelled : DiscoveryJobState::Pending;
  }
  auto Result = Job.Result.get();
  if (Stop || Result.Cancelled || (Cancelled && Cancelled()))
    return DiscoveryJobState::Cancelled;
  S.Img.VerifiedFunctionEntries.merge(Result.VerifiedEntries);
  S.Img.CodeRefTargets.merge(Result.CodeReferences);
  S.Img.CodeNamedFunctionStarts.merge(Result.CodeNamedStarts);
  publishDiscovery(S, std::move(Result.Functions));
  return DiscoveryJobState::Complete;
}
} // namespace

int neverd_session_discover_functions(neverd_session_t Sess) {
  return neverd_session_discover_functions_cancellable(Sess, nullptr, nullptr);
}

int neverd_session_discover_functions_cancellable(neverd_session_t Sess,
                                                  neverd_cancel_probe_fn Probe,
                                                  void *UserData) {
  auto *S = toSession(Sess);
  if (!S)
    return -1;
  S->clearError();
  if (!S->Loaded) {
    S->setError("no binary loaded");
    return -1;
  }
  const std::function<bool()> Cancelled =
      Probe ? std::function<bool()>([&] { return Probe(UserData) != 0; })
            : std::function<bool()>{};
  const auto Stopped = [&] {
    S->setError("function discovery cancelled");
    return -2;
  };
  try {
    S->retireStaleDiscovery();
    if (Cancelled && Cancelled()) {
      if (S->FunctionDiscovery)
        (void)takeDiscoveryJob(*S, true, [] { return true; });
      return Stopped();
    }
    if (detectsFunctions(S->Img) && !S->DiscoveredFunctions) {
      const auto Job = takeDiscoveryJob(*S, true, Cancelled);
      if (Job == DiscoveryJobState::Complete)
        return static_cast<int>(S->Functions.size());
      if (Job == DiscoveryJobState::Cancelled)
        return Stopped();
      // Keep a caller-supplied cancellation probe on the original stack.
      const auto Detect = [&] { return detectFunctions(S->Img, Cancelled); };
      auto Functions = Cancelled ? Detect() : runWithPipelineStack(Detect);
      if (!Functions)
        return Stopped();
      publishDiscovery(*S, std::move(*Functions));
    }
    return static_cast<int>(S->Functions.size());
  } catch (const std::exception &E) {
    S->FunctionDiscovery.reset();
    S->setError(std::string("function discovery failed: ") + E.what());
    return -1;
  } catch (...) {
    S->FunctionDiscovery.reset();
    S->setError("unexpected function discovery failure");
    return -1;
  }
}

int neverd_session_discover_functions_step(neverd_session_t Sess) {
  auto *S = toSession(Sess);
  if (!S)
    return -1;
  S->clearError();
  if (!S->Loaded) {
    S->setError("no binary loaded");
    return -1;
  }
  try {
    // Before the early answer: an image without native discovery, or with it
    // done, must not keep an earlier image's finished job.
    S->retireStaleDiscovery();
    if (!detectsFunctions(S->Img) || S->DiscoveredFunctions)
      return 1;
    if (takeDiscoveryJob(*S, false) == DiscoveryJobState::Complete)
      return 1;
    if (!S->FunctionDiscovery) {
      auto Image = S->Img;
      auto Cancel = std::make_shared<std::atomic<bool>>(false);
      S->FunctionDiscovery.emplace(Session::FunctionDiscoveryJob{
          S->FunctionListRevision,
          std::async(std::launch::async,
                     [Image = std::move(Image), Cancel]() mutable {
                       Session::FunctionDiscoveryResult Result;
                       auto Work = [&] {
                         auto Functions = detectFunctions(Image, [&] {
                           return Cancel->load(std::memory_order_relaxed);
                         });
                         Result.Cancelled = !Functions;
                         if (Functions) {
                           Result.Functions = std::move(*Functions);
                           Result.VerifiedEntries =
                               std::move(Image.VerifiedFunctionEntries);
                           Result.CodeReferences =
                               std::move(Image.CodeRefTargets);
                           Result.CodeNamedStarts =
                               std::move(Image.CodeNamedFunctionStarts);
                         }
                         // An async callable can outlive its invocation until
                         // get(). Do not retain the image while the owner
                         // serves foreground reads.
                         Image = BinaryImage{};
                       };
                       runWithLargeStackThreads(1, Work);
                       return Result;
                     }),
          Cancel});
    }
    return 0;
  } catch (const std::exception &E) {
    S->FunctionDiscovery.reset();
    S->setError(std::string("function discovery failed: ") + E.what());
    return -1;
  } catch (...) {
    S->FunctionDiscovery.reset();
    S->setError("unexpected function discovery failure");
    return -1;
  }
}

int neverd_session_analyze(neverd_session_t Sess) {
  auto *S = toSession(Sess);
  if (S && S->Processor)
    return prepareProcessorView(*S, S->Img.Entry, "cfg") ? 1 : 0;
  return (S->ensurePipeline() && S->synchronizeFunctions()) ? 1 : 0;
}

const char *neverd_session_file_path(neverd_session_t Sess) {
  auto *S = toSession(Sess);
  return S->Loaded ? dupStr(pathToUTF8(S->FilePath)) : dupStr(std::string());
}

const char *neverd_session_arch_name(neverd_session_t Sess) {
  auto *S = toSession(Sess);
  if (S->Processor)
    return dupStr(S->LoadedChoice.Processor);
  return dupStr(S->Loaded ? getArchName(S->Img.Arch) : "unknown");
}

const char *neverd_session_format_name(neverd_session_t Sess) {
  auto *S = toSession(Sess);
  if (S->Processor)
    return dupStr("Plugin");
  return dupStr(S->Loaded ? S->Img.getFormatName() : "unknown");
}

int neverd_session_is_64bit(neverd_session_t Sess) {
  auto *S = toSession(Sess);
  return (S->Loaded && S->Img.is64Bit()) ? 1 : 0;
}

int neverd_session_bitness(neverd_session_t Sess) {
  auto *S = toSession(Sess);
  if (!S || !S->Loaded)
    return 0;
  return static_cast<int>(getBitnessValue(S->Img.Bits));
}

// ===--------------------------------------------------------------------===//
// Function list
// ===--------------------------------------------------------------------===//

int neverd_func_count(neverd_session_t Sess) {
  auto *S = toSession(Sess);
  if (!S || !S->Loaded || !S->synchronizeFunctions())
    return 0;
  return static_cast<int>(S->Functions.size());
}

neverd_va_t neverd_func_entry(neverd_session_t Sess, int Idx) {
  auto *S = toSession(Sess);
  if (!S || !S->Loaded || !S->synchronizeFunctions() || Idx < 0 ||
      Idx >= static_cast<int>(S->Functions.size()))
    return 0;
  return S->Functions[Idx].Entry;
}

int neverd_func_size(neverd_session_t Sess, int Idx) {
  auto *S = toSession(Sess);
  if (!S || !S->Loaded || !S->synchronizeFunctions() || Idx < 0 ||
      Idx >= static_cast<int>(S->Functions.size()))
    return 0;
  return static_cast<int>(S->Functions[Idx].Size);
}

const char *neverd_func_name(neverd_session_t Sess, int Idx) {
  auto *S = toSession(Sess);
  if (!S || !S->Loaded || !S->synchronizeFunctions() || Idx < 0 ||
      Idx >= static_cast<int>(S->Functions.size()))
    return dupStr(std::string());
  return dupStr(S->Functions[Idx].Name);
}

// ===--------------------------------------------------------------------===//
// Function lookup helpers
// ===--------------------------------------------------------------------===//

int neverd_func_find_by_name(neverd_session_t Sess, const char *Name) {
  auto *S = toSession(Sess);
  if (!S || !S->Loaded || !Name || !S->synchronizeFunctions())
    return -1;
  const std::optional<size_t> Index = S->functionIndexNamed(Name);
  return Index ? static_cast<int>(*Index) : -1;
}

int neverd_func_find_by_addr(neverd_session_t Sess, neverd_va_t Addr) {
  auto *S = toSession(Sess);
  if (!S || !S->Loaded || !S->synchronizeFunctions())
    return -1;
  const std::optional<size_t> Index = S->functionIndexAt(Addr);
  return Index ? static_cast<int>(*Index) : -1;
}

// ===--------------------------------------------------------------------===//
// Raw bytes
// ===--------------------------------------------------------------------===//

int neverd_read_bytes(neverd_session_t Sess, neverd_va_t Addr,
                      unsigned char *Buf, int Size) {
  auto *S = toSession(Sess);
  if (!S->Loaded || !Buf || Size <= 0)
    return 0;

  int BytesRead = 0;
  va_t Cur = Addr;
  int Remaining = Size;

  while (Remaining > 0) {
    const Segment *Seg = S->Img.getSegmentFor(Cur);
    if (!Seg)
      break;

    uint64_t OffInSeg64 = Cur - Seg->VA;
    if (OffInSeg64 >= Seg->Data.size())
      break;

    size_t OffInSeg = static_cast<size_t>(OffInSeg64);
    uint64_t VirtualAvail = Seg->Size - OffInSeg64;
    uint64_t MaterializedAvail = Seg->Data.size() - OffInSeg;
    size_t Chunk = static_cast<size_t>(
        std::min<uint64_t>(static_cast<uint64_t>(Remaining),
                           std::min(VirtualAvail, MaterializedAvail)));
    if (Chunk == 0)
      break;

    std::memcpy(Buf + BytesRead, Seg->Data.data() + OffInSeg, Chunk);
    BytesRead += static_cast<int>(Chunk);
    Cur += Chunk;
    Remaining -= static_cast<int>(Chunk);
  }
  return BytesRead;
}

// ===--------------------------------------------------------------------===//
// Error handling + memory management
// ===--------------------------------------------------------------------===//

const char *neverd_last_error(neverd_session_t Sess) {
  return dupStr(toSession(Sess)->LastError);
}

void neverd_free_string(const char *Str) { free(const_cast<char *>(Str)); }

// ===--------------------------------------------------------------------===//
// Session metadata
// ===--------------------------------------------------------------------===//

unsigned long long neverd_session_file_size(neverd_session_t Sess) {
  auto *S = toSession(Sess);
  return S->inputFileSize();
}

neverd_va_t neverd_session_base_addr(neverd_session_t Sess) {
  auto *S = toSession(Sess);
  return S->Loaded ? S->Img.Base : 0;
}

neverd_va_t neverd_session_entry_addr(neverd_session_t Sess) {
  auto *S = toSession(Sess);
  return S->Loaded ? S->Img.Entry : 0;
}

const char *neverd_session_load_diagnostics_json(neverd_session_t Sess) {
  llvm::json::Array Diagnostics;
  const auto *S = toSession(Sess);
  if (S && S->Loaded)
    for (const auto &D : S->Img.LoadDiagnostics)
      Diagnostics.push_back(
          llvm::json::Object{{"code", D.Code}, {"message", D.Message}});
  return dupStr(jsonToString(llvm::json::Value(std::move(Diagnostics))));
}

int neverd_session_segment_count(neverd_session_t Sess) {
  auto *S = toSession(Sess);
  return S->Loaded ? static_cast<int>(S->Img.Segments.size()) : 0;
}

int neverd_session_section_count(neverd_session_t Sess) {
  auto *S = toSession(Sess);
  return S->Loaded ? static_cast<int>(S->Img.Sections.size()) : 0;
}

int neverd_session_import_count(neverd_session_t Sess) {
  auto *S = toSession(Sess);
  return S->Loaded ? static_cast<int>(S->Img.Imports.size()) : 0;
}

int neverd_session_export_count(neverd_session_t Sess) {
  auto *S = toSession(Sess);
  return S->Loaded ? static_cast<int>(S->Img.Exports.size()) : 0;
}

int neverd_session_symbol_count(neverd_session_t Sess) {
  auto *S = toSession(Sess);
  return S->Loaded ? static_cast<int>(S->Img.Symbols.size()) : 0;
}

// ===--------------------------------------------------------------------===//
// Plugin management
// ===--------------------------------------------------------------------===//

int neverd_plugins_load_dir(neverd_session_t Sess, const char *Dir) {
  auto *S = toSession(Sess);
  if (!S || !Dir) {
    if (S)
      S->setError("plugin directory path is null");
    return 0;
  }
  S->clearError();
  const int Loaded = S->PM.loadPluginsFromDir(Dir);
  if (!S->PM.lastError().empty())
    S->setError(S->PM.lastError());
  return Loaded;
}

int neverd_plugins_load_file(neverd_session_t Sess, const char *Path) {
  auto *S = toSession(Sess);
  if (!S || !Path) {
    if (S)
      S->setError("plugin file path is null");
    return 0;
  }
  S->clearError();
  if (!S->PM.loadPluginFile(Path)) {
    S->setError(S->PM.lastError());
    return 0;
  }
  return 1;
}

const char *neverd_plugins_list_json(neverd_session_t Sess) {
  auto *S = toSession(Sess);
  if (!S)
    return nullptr;
  llvm::json::Array Arr;
  for (const auto &P : S->PM.plugins()) {
    const neverd_plugin_t &Descriptor = P.descriptor();
    llvm::json::Object Obj;
    Obj["name"] = Descriptor.Name ? Descriptor.Name : "";
    Obj["version"] = Descriptor.Version ? Descriptor.Version : "";
    Obj["author"] = Descriptor.Author ? Descriptor.Author : "";
    Obj["description"] = Descriptor.Description ? Descriptor.Description : "";
    Obj["type"] = static_cast<int64_t>(Descriptor.Type);
    Obj["kind"] = P.Runtime->kind();
    Obj["path"] = P.Path;
    Arr.push_back(std::move(Obj));
  }
  return dupStr(jsonToString(llvm::json::Value(std::move(Arr))));
}

void neverd_plugins_init(neverd_session_t Sess) {
  auto *S = toSession(Sess);
  if (!S)
    return;
  S->clearError();
  S->PM.initAll(Sess);
  if (!S->PM.lastError().empty())
    S->setError(S->PM.lastError());
}

void neverd_plugins_term(neverd_session_t Sess) {
  auto *S = toSession(Sess);
  if (!S)
    return;
  S->clearError();
  S->PM.termAll();
  if (!S->PM.lastError().empty())
    S->setError(S->PM.lastError());
}

int neverd_plugins_run(neverd_session_t Sess, const char *Name, int Arg) {
  auto *S = toSession(Sess);
  if (!S || !Name)
    return -1;
  S->clearError();
  const int Result = S->PM.runPlugin(Name, Sess, Arg);
  if (Result == -1 && !S->PM.lastError().empty())
    S->setError(S->PM.lastError());
  return Result;
}

const char *neverd_plugins_architecture_json_v1(
    neverd_session_t Sess, const char *Name, const unsigned char *Data,
    size_t Size, const char *RequestJSON, size_t RequestSize) {
  auto *S = toSession(Sess);
  if (!S)
    return nullptr;
  try {
    S->clearError();
    if ((!Data && Size) || !RequestJSON || !RequestSize ||
        Size > BytecodeRecoveryInputLimit ||
        RequestSize > BytecodeRecoveryInputLimit) {
      S->setError("invalid or oversized architecture query buffer");
      return nullptr;
    }
    const auto Result = S->PM.architecture(
        Name, {Data ? reinterpret_cast<const char *>(Data) : "", Size},
        {RequestJSON, RequestSize});
    if (Result.empty()) {
      S->setError(S->PM.lastError());
      return nullptr;
    }
    return dupStr(Result);
  } catch (...) {
    return nullptr;
  }
}

int neverd_plugins_count(neverd_session_t Sess) {
  auto *S = toSession(Sess);
  return S ? static_cast<int>(S->PM.plugins().size()) : 0;
}

void neverd_plugins_dispatch_event(neverd_session_t Sess, const void *Event) {
  if (!Event)
    return;
  auto *S = toSession(Sess);
  if (!S)
    return;
  S->clearError();
  S->PM.dispatchEvent(*static_cast<const neverd_event_t *>(Event));
  if (!S->PM.lastError().empty())
    S->setError(S->PM.lastError());
}

// ===--------------------------------------------------------------------===//
// Version info
// ===--------------------------------------------------------------------===//

const char *neverd_version(void) {
  return dupStr(std::string(ProjectName) + " v" + VersionString);
}

const char *neverd_project_name(void) { return dupStr(ProjectName); }

const char *neverd_version_number(void) { return dupStr(VersionString); }
