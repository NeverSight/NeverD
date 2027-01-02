//===- PipelineLowIRDetail.h - LowIR pipeline internals --------*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// Private helpers shared only by the LowIR pipeline and its focused tests.
///
//===----------------------------------------------------------------------===//

#ifndef NEVERD_LIB_PIPELINE_PIPELINELOWIRDETAIL_H
#define NEVERD_LIB_PIPELINE_PIPELINELOWIRDETAIL_H

#include "neverd/ir/IntegerCallArguments.h"
#include "neverd/ir/intrinsics/Intrinsics.h"
#include "neverd/ir/low/FormattedCall.h"
#include "neverd/ir/low/LowIR.h"
#include "neverd/loader/BinaryImage.h"
#include "neverd/loader/ItaniumVTable.h"
#include "neverd/loader/ReadOnlyBytesScope.h"
#include "neverd/pipeline/Pipeline.h"

#include "llvm/ADT/ArrayRef.h"

#include <cstddef>
#include <map>
#include <memory>
#include <optional>
#include <set>
#include <unordered_map>
#include <vector>

namespace neverd {

class ImageCallIndexes;

/// What every run reads of an image's symbols: the padding-boundary guesses
/// (BinaryImage::boundaryGuessFunctionStarts) and the starts of the other
/// function symbols, sorted and each once.  An image holds tens of thousands
/// of symbols, which each selected-function run read several times.  A cache
/// keeps it for the image its owner leaves unchanged; the tables it was read
/// from guard it, as Impl::matches guards the facts.
struct PipelineAnalysisCache::SymbolInventory {
  SymbolInventory(const BinaryImage &Img,
                  std::shared_ptr<const ImageCallIndexes> Calls);

  /// \p Img's inventory as \p Cache keeps it; one read now when \p Cache
  /// keeps none for \p Img, which it then keeps.
  static std::shared_ptr<const SymbolInventory>
  of(const BinaryImage &Img, PipelineAnalysisCache &Cache);

  /// Whether this was read from \p Img as it stands.
  bool readFrom(const BinaryImage &Img) const;

  /// Borrow the index already built by a LowIR selection over this
  /// inventory. Conversion alone does not need to build another one.
  const ExecutableCodeOwnerIndex *
  existingCodeOwners(const PipelineAnalysisCache &Cache) const;

  /// The name of the function at every address an export or a symbol names
  /// (functionNamesAt), read from \p Img, which this was read from, on the
  /// first request.  Every other address is named `sub_` and its address.
  const std::map<va_t, std::string> &
  functionNames(const BinaryImage &Img) const;

  /// The addresses that name a runtime routine one intrinsic models in
  /// \p Img, which this was read from (runtimeRoutineCallsOf), read on the
  /// first request.
  const std::map<va_t, Intrinsic> &
  runtimeRoutineCalls(const BinaryImage &Img) const;
  const ItaniumVTableIndex &virtualTables(const BinaryImage &Img) const;

  /// The catch continuations of \p Img's FH4 handlers that lie in another
  /// function of their record (pipeline_detail::fh4ContinuationCandidates),
  /// read on the first request.  The cache's owner resets it before the
  /// image's exception metadata changes.
  const std::vector<std::pair<va_t, va_t>> &
  fh4ContinuationCandidates(const BinaryImage &Img) const;

  const std::set<va_t> BoundaryGuesses;
  const std::vector<va_t> Starts;
  /// The addresses the image's exports name, sorted and each once.
  const std::vector<va_t> ExportStarts;
  /// Read-only range queries share the sorted fixups of the same unchanged
  /// image across workers and successive function selections.
  const ReadOnlyBytesIndex Fixups;
  const std::shared_ptr<const ImageCallIndexes> Calls;

private:
  const std::pair<va_t, va_t> *RangeData;
  size_t RangeCount;
  size_t ContinuationCount;
  /// BoundaryGuesses leave out the starts code names, which detection adds.
  size_t CodeNamedCount;
  mutable std::optional<std::map<va_t, Intrinsic>> RuntimeRoutineCalls;
  mutable std::optional<ItaniumVTableIndex> VirtualTables;
  mutable std::optional<std::vector<std::pair<va_t, va_t>>>
      FH4ContinuationCandidates;
};

/// Image-wide import counts and fixed native call declarations, resolved
/// against the same image and debug context for omitted-callee recovery.
struct ImageImportCounts {
  const BinaryImage *Image = nullptr;
  const DebugContext *Debug = nullptr;
  const Import *ImportData = nullptr;
  size_t ImportCount = 0;
  const RelocationEntry *RelocationData = nullptr;
  size_t RelocationCount = 0;
  const Export *ExportData = nullptr;
  size_t ExportCount = 0;
  const Symbol *SymbolData = nullptr;
  size_t SymbolCount = 0;
  std::map<va_t, int> Counts;
  std::map<va_t, int> StackArgs;
  std::set<va_t> StackSlots;
  std::map<va_t, FloatingCallArguments> FloatingArguments;
  std::map<va_t, FixedIntegerCallArguments> IntegerArguments;
  std::map<va_t, std::vector<uint16_t>> VariadicArguments;
  /// Whether these were read from \p Img as it is, with \p Dbg.
  bool readFrom(const BinaryImage &Img, const DebugContext *Dbg) const {
    return Image == &Img && Debug == Dbg && ImportData == Img.Imports.data() &&
           ImportCount == Img.Imports.size() &&
           RelocationData == Img.Relocations.data() &&
           RelocationCount == Img.Relocations.size() &&
           ExportData == Img.Exports.data() &&
           ExportCount == Img.Exports.size() &&
           SymbolData == Img.Symbols.data() &&
           SymbolCount == Img.Symbols.size();
  }
};

/// The analysis cache a run of \p Img under \p Opts shares with other runs:
/// a restricted x64, i386, AArch64 or ARM run's.  Other runs keep what they
/// read to themselves.
inline PipelineAnalysisCache *sharedAnalysisCache(const BinaryImage &Img,
                                                  const PipelineOptions &Opts) {
  const bool Restricted =
      !Opts.OnlyFunctionEntries.empty() || Opts.MaxFunctions != 0;
  return Restricted && (Img.Arch == Arch::X64 || Img.Arch == Arch::X86 ||
                        Img.Arch == Arch::AArch64 || Img.Arch == Arch::ARM)
             ? Opts.AnalysisCache
             : nullptr;
}

} // namespace neverd

namespace neverd::pipeline_detail {

/// The catch continuations \p Img's complete FH4 handlers name outside the
/// function that declares them, each with the one other function of the
/// same function information record that holds it past its start, where
/// the continuation is code: pairs of that function's start and the
/// continuation.
std::vector<std::pair<va_t, va_t>>
fh4ContinuationCandidates(const BinaryImage &Img);

/// A widened logical table root aliases another logical table when their
/// identities agree or any of their physically occupied storage overlaps.
bool tableObjectSummaryMayAlias(
    const BinaryImage &Img, va_t RootIdentity,
    llvm::ArrayRef<JumpTableStorageRange> RootRanges, va_t OwnerIdentity,
    llvm::ArrayRef<JumpTableStorageRange> OwnerRanges,
    size_t *WorkRemaining = nullptr);

struct ModuleJumpTableArbitrationTestResult {
  std::set<va_t> UnsafeBranches;
  bool AnalysisComplete = false;
  std::set<va_t> ProtectedRelocationSlots;
};

/// Focused test seam for the otherwise private module ownership fixed point.
ModuleJumpTableArbitrationTestResult arbitrateModuleJumpTablesForTesting(
    const BinaryImage &Img, const std::vector<LowFunc> &Funcs,
    std::optional<size_t> TestBudget = std::nullopt);

struct ReturnedCodeEvidenceTestResult {
  std::vector<std::set<va_t>> TargetsByFunction;
  std::vector<bool> CompleteByFunction;
  std::vector<std::vector<LowCxxContinuationExitEvidence>>
      OccurrencesByFunction;
  bool AnalysisComplete = false;
};

/// Focused seam for checking that an occurrence-authenticated code address,
/// rather than a numerically equal scalar, reaches an ordinary return value.
ReturnedCodeEvidenceTestResult collectReturnedCodeEvidenceForTesting(
    const BinaryImage &Img, const std::vector<LowFunc> &Funcs,
    const std::set<va_t> &CandidateTargets,
    std::optional<size_t> TestBudget = std::nullopt);

struct WindowsEHContinuationRootTestResult {
  std::map<va_t, std::set<va_t>> RootsByOwner;
  std::map<va_t, std::vector<LowSEHLocalUnwindEvidence>> LocalUnwindsByOwner;
  bool AnalysisComplete = false;
};

/// Focused seam for the exact ABI evidence used to attach disconnected
/// Windows exception continuations to one physical LowIR owner.
WindowsEHContinuationRootTestResult collectWindowsEHContinuationRootsForTesting(
    const BinaryImage &Img, const std::vector<LowFunc> &Funcs,
    const std::set<va_t> &FunctionEntries,
    std::optional<size_t> TestBudget = std::nullopt,
    bool CompleteModule = true);

/// Selected ELF x64 entries and the integer arguments set to constants
/// in the calling block of each directly observed call. Ambiguous frames
/// and unresolved direct sites withhold the entry. Source hints only:
/// absence of other sites does not certify an internal ABI.
using ConstantArguments = std::map<uint64_t, uint64_t>;
using ObservedArguments = std::map<va_t, std::vector<ConstantArguments>>;
ObservedArguments observeDirectArguments(const BinaryImage &Img,
                                         const std::vector<LowFunc> &Bodies,
                                         const std::set<va_t> &Targets);

/// Entries with at least one such call where every observed caller
/// replaces the integer result on fall-through before reading any part.
/// For an incidental loop limit, also accept a single unobserved
/// epilogue forwarding to callers which perform the same overwrite.
std::set<va_t> overwrittenDirectResults(const BinaryImage &Img,
                                        const PipelineResult &Result,
                                        const std::set<va_t> &Targets,
                                        const std::set<va_t> &LoopBounds);

/// Types of the conversions of an unmodified, read-only printf format.
std::optional<std::vector<TypeRef>>
staticPrintfArguments(const BinaryImage &Img, va_t Format);

/// The calls in \p F to a printf-family routine whose format is a constant
/// string the image holds, keyed by the call instruction's address, added
/// to \p Calls.  Only a convention that places every argument a format
/// names lists them (CallArgumentConvention::FormattedCallArguments).
/// With \p Shared, also the calls that paths with different formats share.
void collectFormattedCalls(const BinaryImage &Img, const LowFunc &F,
                           std::map<va_t, FormattedCall> &Calls,
                           std::vector<SharedFormattedCall> *Shared = nullptr);

/// The same for \p Blocks, which other roots than the first block enter
/// where \p HasIndependentRoots: where \p Roots gives the addresses they
/// begin at, a block one begins begins with nothing known, as the first does
/// (a landing pad); otherwise only a block's own formats bind.
void collectFormattedCalls(const BinaryImage &Img,
                           llvm::ArrayRef<LowBlock> Blocks,
                           std::map<va_t, FormattedCall> &Calls,
                           bool HasIndependentRoots = false,
                           const std::set<va_t> *Roots = nullptr,
                           std::vector<SharedFormattedCall> *Shared = nullptr);
/// \p Source with a call of its own on each path of \p Shared, as the
/// program was written before the compiler merged the paths' equal ends:
/// the path's block runs a copy of the shared block up to the call, and goes
/// on where the call returns.  \p Calls gets what the calls of the result
/// pass, by the address each has there.  None where nothing changes.
std::optional<LowFunc>
projectSharedFormattedCalls(const LowFunc &Source,
                            llvm::ArrayRef<SharedFormattedCall> Shared,
                            std::map<va_t, FormattedCall> &Calls);

/// The index in \p Audits of each entry's first audit, the one a search from
/// the front finds: each of a whole image's functions looks up its own.
std::unordered_map<va_t, size_t>
firstFunctionAudits(const std::vector<PipelineFunctionAudit> &Audits);

/// Give a checked format its own address operands in source MedIR. A
/// conversion reading the same machine word can still require the integer.
void projectSelectedLogFormats(const BinaryImage &Image, MedFunc &F);

} // namespace neverd::pipeline_detail

#endif // NEVERD_LIB_PIPELINE_PIPELINELOWIRDETAIL_H
