//===- ExceptionTable.h - Image-wide exception table ---------*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// The image-wide \ref ExceptionInfo container: every decoded runtime-function
/// record, the state shared between them (CIEs, Go module data, the Rust and
/// Objective-C runtime facts), and the address index that answers which record
/// covers a given VA.
///
//===----------------------------------------------------------------------===//

#ifndef NEVERD_LOADER_EXCEPTIONTABLE_H
#define NEVERD_LOADER_EXCEPTIONTABLE_H

#include "neverd/loader/ExceptionCommon.h"
#include "neverd/loader/ExceptionFunction.h"
#include "neverd/loader/ExceptionModel.h"
#include "neverd/loader/LanguageEHDwarf.h"
#include "neverd/loader/LanguageEHGo.h"
#include "neverd/loader/LanguageEHObjC.h"
#include "neverd/loader/LanguageEHRust.h"
#include "neverd/loader/Limits.h"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <set>
#include <string>
#include <vector>

namespace neverd {

/// Image-wide exception table plus a stable address index.  Runtime records
/// may overlap because chained entries and ARM fragments describe one logical
/// function, so lookup returns the most specific containing range.
struct ExceptionInfo {
  std::vector<ExceptionFunction> Functions;
  ExceptionParseStatus ParseStatus = ExceptionParseStatus::Complete;
  uint32_t DirectoryRVA = 0;
  uint32_t DirectorySize = 0;
  std::vector<size_t> FunctionIndex;
  /// Independent entries, distinct from the starts of unwind frame ranges.
  /// A primary frame may start after its function's first instruction.
  std::vector<va_t> PrimaryFunctionEntries;
  /// Widest indexed code range. findFunction only walks starts inside
  /// `[Address - MaxCodeSize, Address]` plus any hit, so `--func` on a
  /// large PE is logarithmic instead of a full pdata scan.
  uint64_t MaxCodeSize = 0;
  std::vector<std::string> Diagnostics;

  /// Models present in this image.  A single image legitimately carries more
  /// than one: a MinGW PE has both `.pdata` and Itanium tables, and a Go
  /// program that links cgo has Go frames beside DWARF ones.
  std::vector<ExceptionModel> Models;

  /// Which language runtime produced this image, classified from its sections,
  /// symbols, and embedded runtime banners.  A model does not imply a runtime:
  /// an Itanium LSDA is emitted by C, C++, and Rust alike, so a consumer that
  /// needs to know what a landing pad *does* reads this rather than inferring
  /// it from \ref Models.
  LanguageRuntimeInfo Runtime;

  /// Every CIE referenced by a decoded FDE, keyed by its section offset.  CIEs
  /// are shared by many FDEs, so they are stored once here rather than copied
  /// into each function record.
  std::vector<DwarfCIE> CIEs;

  /// Go runtime module state, present when the image carries a `pclntab`.
  /// Held once per image because every Go function record resolves its offsets
  /// against these bases.
  std::optional<GoModuleInfo> GoModule;

  /// Rust panic machinery, present when the image links the Rust runtime.
  std::optional<RustRuntimeInfo> RustRuntime;

  /// Objective-C exception machinery, present when the image links one of the
  /// Objective-C runtimes.
  std::optional<ObjCRuntimeInfo> ObjCRuntime;

  /// Image-owned parse state (frame sections, directories, and other records
  /// that are not attributable to one function).  Function contributions are
  /// folded in by \ref rebuildParseSummary instead of being irreversibly
  /// merged here.  This and the summary bookkeeping are appended after the
  /// original data fields so positional aggregate initializers stay valid.
  std::optional<ExceptionDecodeState> StructuralDecode;

  /// Compatibility-summary boundary used to absorb contributions from older
  /// decoders.  Consumers should treat these fields as rebuild bookkeeping.
  size_t AggregatedDiagnosticCount = 0;
  ExceptionParseStatus AggregatedParseStatus = ExceptionParseStatus::Complete;
  bool HasAggregatedSummary = false;

  /// Only these range starts can be continuations. The first record's
  /// current parse status and any independent entry still decide a hit.
  /// An index supplied without rebuildIndex() has no such filter.
  struct ContinuationRecord {
    va_t Begin;
    size_t Index;
  };
  std::optional<std::vector<ContinuationRecord>> PossibleContinuations;

  /// Preserve the compatibility state of decoders that have not adopted
  /// structured provenance yet.
  ///
  /// Once a summary has been rebuilt, later legacy decoders can still append
  /// image diagnostics and raise its status.  The recorded boundary captures
  /// exactly that appended suffix before the next rebuild, without inspecting
  /// or deleting diagnostic text.  Function-owned status remains represented
  /// by the functions themselves.
  void captureUnstructuredParseContributions() {
    if (!StructuralDecode) {
      StructuralDecode.emplace();
      StructuralDecode->ParseStatus = ParseStatus;
      StructuralDecode->Diagnostics = Diagnostics;
      AggregatedDiagnosticCount = Diagnostics.size();
      AggregatedParseStatus = ParseStatus;
      HasAggregatedSummary = true;
      return;
    }

    if (HasAggregatedSummary &&
        Diagnostics.size() > AggregatedDiagnosticCount) {
      StructuralDecode->Diagnostics.insert(
          StructuralDecode->Diagnostics.end(),
          Diagnostics.begin() + AggregatedDiagnosticCount, Diagnostics.end());
    }

    ExceptionParseStatus FunctionStatus = ExceptionParseStatus::Complete;
    for (const ExceptionFunction &F : Functions)
      FunctionStatus = mergeExceptionParseStatus(FunctionStatus, F.ParseStatus);
    const ExceptionParseStatus ExplainedStatus =
        mergeExceptionParseStatus(AggregatedParseStatus, FunctionStatus);
    if (static_cast<unsigned>(ParseStatus) >
        static_cast<unsigned>(ExplainedStatus))
      StructuralDecode->mergeStatus(ParseStatus);
  }

  ExceptionDecodeState &structuralDecodeState() {
    captureUnstructuredParseContributions();
    return *StructuralDecode;
  }

  /// Recompute compatibility status and diagnostics from their owners.
  void rebuildParseSummary() {
    if (!StructuralDecode)
      return;
    ParseStatus = StructuralDecode->ParseStatus;
    Diagnostics = StructuralDecode->Diagnostics;
    for (const ExceptionFunction &F : Functions) {
      ParseStatus = mergeExceptionParseStatus(ParseStatus, F.ParseStatus);
      Diagnostics.insert(Diagnostics.end(), F.Diagnostics.begin(),
                         F.Diagnostics.end());
    }
    AggregatedDiagnosticCount = Diagnostics.size();
    AggregatedParseStatus = ParseStatus;
    HasAggregatedSummary = true;
  }

  /// Section offset -> index into \ref CIEs.
  const DwarfCIE *findCIE(uint64_t SectionOffset) const {
    for (const DwarfCIE &CIE : CIEs)
      if (CIE.SectionOffset == SectionOffset)
        return &CIE;
    return nullptr;
  }

  bool hasModel(ExceptionModel Model) const {
    return std::find(Models.begin(), Models.end(), Model) != Models.end();
  }

  void addModel(ExceptionModel Model) {
    if (Model != ExceptionModel::None && !hasModel(Model))
      Models.push_back(Model);
  }

  static bool isContinuationRange(const ExceptionFunction &F) {
    return F.Kind != RuntimeFunctionKind::Primary ||
           (F.FunctionEntry && F.FunctionEntry != F.CodeRange.Begin);
  }

  void rebuildIndex() {
    // Break ties by original position so that equal ranges keep their order.
    // A strictly ordered index of the right size already covers every record.
    const auto Before = [&](size_t A, size_t B) {
      const auto &RA = Functions[A].CodeRange;
      const auto &RB = Functions[B].CodeRange;
      if (RA.Begin != RB.Begin)
        return RA.Begin < RB.Begin;
      if (RA.size() != RB.size())
        return RA.size() < RB.size();
      return A < B;
    };
    const bool Ordered =
        FunctionIndex.size() == Functions.size() &&
        std::all_of(FunctionIndex.begin(), FunctionIndex.end(),
                    [&](size_t I) { return I < Functions.size(); }) &&
        std::adjacent_find(FunctionIndex.begin(), FunctionIndex.end(),
                           [&](size_t A, size_t B) { return !Before(A, B); }) ==
            FunctionIndex.end();
    if (!Ordered) {
      FunctionIndex.resize(Functions.size());
      for (size_t I = 0; I < Functions.size(); ++I)
        FunctionIndex[I] = I;
      if (!std::is_sorted(FunctionIndex.begin(), FunctionIndex.end(), Before))
        std::sort(FunctionIndex.begin(), FunctionIndex.end(), Before);
    }

    MaxCodeSize = 0;
    if (!PossibleContinuations)
      PossibleContinuations.emplace();
    auto &Starts = *PossibleContinuations;
    Starts.clear();
    PrimaryFunctionEntries.clear();
    PrimaryFunctionEntries.reserve(Functions.size());
    std::optional<va_t> Previous;
    for (size_t I : FunctionIndex) {
      const ExceptionFunction &F = Functions[I];
      if (F.CodeRange.size() > MaxCodeSize)
        MaxCodeSize = F.CodeRange.size();
      // findFunctionEntry selects the first range at a given start, even
      // when that range is malformed or empty.
      if (Previous != F.CodeRange.Begin && isContinuationRange(F))
        Starts.push_back({F.CodeRange.Begin, I});
      Previous = F.CodeRange.Begin;
      if (F.Kind != RuntimeFunctionKind::Primary || !F.CodeRange.isValid() ||
          F.ParseStatus == ExceptionParseStatus::Malformed)
        continue;
      const va_t Entry = F.FunctionEntry ? F.FunctionEntry : F.CodeRange.Begin;
      if (Entry <= F.CodeRange.Begin)
        PrimaryFunctionEntries.push_back(Entry);
    }
    if (!std::is_sorted(PrimaryFunctionEntries.begin(),
                        PrimaryFunctionEntries.end()))
      std::sort(PrimaryFunctionEntries.begin(), PrimaryFunctionEntries.end());
    PrimaryFunctionEntries.erase(std::unique(PrimaryFunctionEntries.begin(),
                                             PrimaryFunctionEntries.end()),
                                 PrimaryFunctionEntries.end());
  }

  const ExceptionFunction *findFunction(va_t Address) const {
    if (FunctionIndex.empty())
      return nullptr;
    size_t Lo = 0;
    size_t Hi = FunctionIndex.size();
    while (Lo < Hi) {
      const size_t Mid = Lo + (Hi - Lo) / 2;
      const size_t I = FunctionIndex[Mid];
      if (I < Functions.size() && Functions[I].CodeRange.Begin <= Address)
        Lo = Mid + 1;
      else
        Hi = Mid;
    }
    const ExceptionFunction *Best = nullptr;
    if (Lo > 0) {
      const size_t Near = FunctionIndex[Lo - 1];
      if (Near < Functions.size() &&
          Functions[Near].CodeRange.contains(Address))
        Best = &Functions[Near];
    }
    // A huge or malformed range would make MaxCodeSize span the image.
    // Walk a bounded nest window after the nearest start; pdata is
    // almost always disjoint, so the first hit is the owner.
    const uint64_t Window =
        MaxCodeSize == 0
            ? 0
            : std::min<uint64_t>(
                  MaxCodeSize,
                  ::neverd::limits::loader::
                      kExceptionTableFindFunctionWindowMinArgument2);
    const va_t WalkFloor = Window != 0 && Address >= Window
                               ? Address - static_cast<va_t>(Window)
                               : 0;
    unsigned Nest = 0;
    for (size_t N = Lo;
         N > 0 &&
         Nest <
             ::neverd::limits::loader::kExceptionTableFindFunctionNestLimit;) {
      const size_t I = FunctionIndex[--N];
      if (I >= Functions.size())
        continue;
      const ExceptionFunction &F = Functions[I];
      if (F.CodeRange.Begin < WalkFloor)
        break;
      if (!F.CodeRange.contains(Address))
        continue;
      ++Nest;
      if (!Best || F.CodeRange.size() < Best->CodeRange.size())
        Best = &F;
    }
    return Best;
  }

  ExceptionFunction *findFunction(va_t Address) {
    return const_cast<ExceptionFunction *>(
        static_cast<const ExceptionInfo *>(this)->findFunction(Address));
  }

  /// A part of a function's code that lies apart from its body.
  struct OutlyingChunk {
    ExceptionAddressRange Range;
    /// The entry of the function the part belongs to.
    va_t Function = 0;
  };

  /// The parts of functions' code that chained records cover past a gap in
  /// their bodies, in address order, merged where two of one function meet.
  /// Compilers move a function's cold paths out of line, and a disassembler
  /// lists each such part as a chunk of its function; the chained records
  /// that continue a body without a gap are the body itself
  /// (ExceptionFunction::contiguousEnd).
  std::vector<OutlyingChunk> outlyingChunks() const {
    std::set<va_t> ChainedBegins;
    for (const ExceptionFunction &F : Functions)
      if (F.Kind == RuntimeFunctionKind::Chained && F.CodeRange.isValid())
        ChainedBegins.insert(F.CodeRange.Begin);
    std::vector<OutlyingChunk> Chunks;
    for (const ExceptionFunction &F : Functions) {
      if (F.Kind != RuntimeFunctionKind::Primary || !F.CodeRange.isValid())
        continue;
      const va_t Entry =
          F.FunctionEntry != 0 ? F.FunctionEntry : F.CodeRange.Begin;
      const va_t BodyEnd = F.contiguousEnd();
      for (const ExceptionAddressRange &Fragment : F.FragmentRanges)
        if (Fragment.isValid() && ChainedBegins.count(Fragment.Begin) &&
            (Fragment.Begin < F.CodeRange.Begin || Fragment.Begin >= BodyEnd))
          Chunks.push_back({Fragment, Entry});
    }
    std::sort(Chunks.begin(), Chunks.end(),
              [](const OutlyingChunk &A, const OutlyingChunk &B) {
                return A.Range.Begin < B.Range.Begin;
              });
    size_t Count = 0;
    for (const OutlyingChunk &Chunk : Chunks) {
      if (Count != 0 && Chunks[Count - 1].Function == Chunk.Function &&
          Chunks[Count - 1].Range.End == Chunk.Range.Begin)
        Chunks[Count - 1].Range.End = Chunk.Range.End;
      else
        Chunks[Count++] = Chunk;
    }
    Chunks.resize(Count);
    return Chunks;
  }

  /// Scope filters and handlers of registration records that are code of the
  /// function installing the record rather than functions of their own: an
  /// x86 filter runs in that function's frame, and its handler continues the
  /// function after the unwind.  An address a primary record begins at stays a
  /// function. Outside the installing range, a checked callback may also
  /// have a separate callable role. Its table field supplies no such proof.
  std::set<va_t> registrationScopeThunks(
      const std::set<va_t> *CheckedOutOfLine = nullptr) const {
    std::set<va_t> Thunks;
    for (const ExceptionFunction &F : Functions) {
      if (!F.Registration)
        continue;
      const bool AllowSeparate =
          CheckedOutOfLine && F.CodeRange.isValid() &&
          F.ParseStatus == ExceptionParseStatus::Complete;
      for (const RegistrationScopeRecord &Scope : F.Registration->Scopes)
        for (const va_t Thunk : {Scope.FilterVA, Scope.HandlerVA}) {
          if (Thunk == 0 || Thunk == F.CodeRange.Begin)
            continue;
          if (AllowSeparate && !F.CodeRange.contains(Thunk) &&
              CheckedOutOfLine->count(Thunk))
            continue;
          Thunks.insert(Thunk);
        }
    }
    if (Thunks.empty())
      return Thunks;
    for (const ExceptionFunction &F : Functions) {
      // A frame can begin after its function's first instruction.
      if (F.Kind == RuntimeFunctionKind::Primary && F.CodeRange.isValid())
        Thunks.erase(F.FunctionEntry ? F.FunctionEntry : F.CodeRange.Begin);
    }
    return Thunks;
  }

  /// First runtime-function record whose range starts exactly at Address.
  const ExceptionFunction *findFunctionEntry(va_t Address) const {
    if (FunctionIndex.empty())
      return nullptr;
    size_t Lo = 0;
    size_t Hi = FunctionIndex.size();
    while (Lo < Hi) {
      const size_t Mid = Lo + (Hi - Lo) / 2;
      const size_t I = FunctionIndex[Mid];
      if (I >= Functions.size() || Functions[I].CodeRange.Begin < Address)
        Lo = Mid + 1;
      else
        Hi = Mid;
    }
    if (Lo >= FunctionIndex.size())
      return nullptr;
    const size_t I = FunctionIndex[Lo];
    if (I < Functions.size() && Functions[I].CodeRange.Begin == Address)
      return &Functions[I];
    return nullptr;
  }

  bool hasFunctionEntry(va_t Address) const {
    return findFunctionEntry(Address) != nullptr;
  }

  /// Callable identity comes from a primary entry, not any frame-range start.
  bool hasPrimaryFunctionEntry(va_t Address) const {
    return std::binary_search(PrimaryFunctionEntries.begin(),
                              PrimaryFunctionEntries.end(), Address);
  }

  bool isFunctionContinuationAt(va_t Address) const {
    const ExceptionFunction *F;
    if (PossibleContinuations) {
      const auto &Starts = *PossibleContinuations;
      const auto It = std::lower_bound(
          Starts.begin(), Starts.end(), Address,
          [](const ContinuationRecord &R, va_t A) { return R.Begin < A; });
      if (It == Starts.end() || It->Begin != Address ||
          It->Index >= Functions.size())
        return false;
      F = &Functions[It->Index];
    } else {
      F = findFunctionEntry(Address);
    }
    if (hasPrimaryFunctionEntry(Address))
      return false;
    return F && F->CodeRange.Begin == Address && F->CodeRange.isValid() &&
           F->ParseStatus != ExceptionParseStatus::Malformed &&
           isContinuationRange(*F);
  }

  /// First runtime-function whose Begin is strictly greater than Address.
  const ExceptionFunction *nextFunctionAfter(va_t Address) const {
    if (FunctionIndex.empty())
      return nullptr;
    size_t Lo = 0;
    size_t Hi = FunctionIndex.size();
    while (Lo < Hi) {
      const size_t Mid = Lo + (Hi - Lo) / 2;
      const size_t I = FunctionIndex[Mid];
      if (I >= Functions.size() || Functions[I].CodeRange.Begin <= Address)
        Lo = Mid + 1;
      else
        Hi = Mid;
    }
    if (Lo >= FunctionIndex.size())
      return nullptr;
    const size_t I = FunctionIndex[Lo];
    if (I < Functions.size() && Functions[I].CodeRange.Begin > Address)
      return &Functions[I];
    return nullptr;
  }
};

} // namespace neverd

#endif // NEVERD_LOADER_EXCEPTIONTABLE_H
