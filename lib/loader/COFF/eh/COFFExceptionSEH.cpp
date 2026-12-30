//===- COFFExceptionSEH.cpp - Native SEH scope-table decoding -------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//

#include "COFFExceptionDetail.h"

#include "neverd/loader/BinaryImage.h"
#include "neverd/loader/COFF/COFFException.h"
#include "neverd/support/BinaryEncoding.h"

#include "llvm/ADT/STLExtras.h"
#include "llvm/ADT/StringExtras.h"

#include <cstdint>
#include <limits>
#include <optional>
#include <utility>
#include <vector>

namespace neverd::coff_loader::detail {

namespace {

/// MSVC may outline `__except(1)` as a tiny ARM64 filter thunk instead of
/// placing the literal catch-all sentinel in the scope table. Recognize only
/// exact constant-return bodies, optionally surrounded by the standard frame
/// save/restore sequence. Anything with another load, store, branch, or call
/// remains an ordinary filter. The caller retains the original thunk address
/// so semantic normalization never becomes a claim of byte-exact provenance.
bool isAArch64ConstantTrueFilter(const BinaryImage &Img, va_t FilterVA) {
  if (Img.Arch != Arch::AArch64 || (FilterVA & 3u) != 0)
    return false;

  if (const uint8_t *Code = Img.readVA(FilterVA, 2 * sizeof(uint32_t))) {
    if (readLE<uint32_t>(Code) == 0x52800020u &&
        readLE<uint32_t>(Code + 4) == 0xd65f03c0u)
      return true; // mov w0, #1; ret
  }

  const uint8_t *Code = Img.readVA(FilterVA, 5 * sizeof(uint32_t));
  return Code && readLE<uint32_t>(Code) == 0xa9bf7bfdu &&
         readLE<uint32_t>(Code + 4) == 0xaa0103fdu &&
         readLE<uint32_t>(Code + 8) == 0x52800020u &&
         readLE<uint32_t>(Code + 12) == 0xa8c17bfdu &&
         readLE<uint32_t>(Code + 16) == 0xd65f03c0u;
}

} // namespace

/// True when \p Range is wholly covered by some runtime function of the image.
///
/// A `__C_specific_handler` scope table is emitted once per function *group*:
/// the parent's table is the union over the parent and every funclet MSVC
/// split out, and each funclet additionally carries its own copy of the
/// entries that fall inside it.  An entry outside the referencing runtime
/// function is therefore not corrupt.  In a funclet, which has a handler of
/// its own, it cannot be selected from that frame, because dispatch compares
/// the faulting PC against the range.  In a chained fragment of the function
/// it is selected: unwinding a fault there follows the chain to this record's
/// handler (ExceptionFunction::FragmentRanges).  What must hold either way is
/// that the range names real code described by unwind information, which is
/// what this proves.
bool isCoveredByRuntimeFunction(const BinaryImage &Img,
                                const ExceptionAddressRange &Range) {
  const ExceptionInfo &Info = Img.ExceptionMetadata;
  for (size_t I : Info.FunctionIndex) {
    if (I >= Info.Functions.size())
      continue;
    const ExceptionFunction &Candidate = Info.Functions[I];
    if (Candidate.CodeRange.Begin > Range.Begin)
      break;
    if (Candidate.CodeRange.contains(Range))
      return true;
  }
  return false;
}

static bool readScopes(ExceptionFunction &F, const BinaryImage &Img,
                       SEHExceptionInfo &Info,
                       std::vector<SEHScopeRecord> &Empty) {
  auto Count = readScalar<uint32_t>(Img, F.HandlerDataVA);
  if (!Count || *Count > MaxLanguageRecords) {
    diagnose(F, ExceptionParseStatus::Malformed,
             "invalid __C_specific_handler scope count");
    return false;
  }
  const uint64_t ByteSize = uint64_t(*Count) * 16;
  if (ByteSize > std::numeric_limits<size_t>::max() ||
      F.HandlerDataVA > InvalidVA - 4) {
    diagnose(F, ExceptionParseStatus::Malformed,
             "SEH scope table size overflows");
    return false;
  }
  const uint8_t *Records = nullptr;
  if (ByteSize && !readBytes(Img, F.HandlerDataVA + 4,
                             static_cast<size_t>(ByteSize), Records)) {
    diagnose(F, ExceptionParseStatus::Malformed,
             "truncated __C_specific_handler scope table");
    return false;
  }

  Info.Scopes.reserve(*Count);
  for (uint32_t I = 0; I < *Count; ++I) {
    const uint8_t *R = Records + uint64_t(I) * 16;
    uint32_t BeginRVA = readLE<uint32_t>(R);
    uint32_t EndRVA = readLE<uint32_t>(R + 4);
    uint32_t FilterRVA = readLE<uint32_t>(R + 8);
    uint32_t JumpRVA = readLE<uint32_t>(R + 12);
    SEHScopeRecord Scope;
    // An optimizer can collapse a guarded body to nothing while the scope
    // record survives, as `__try { } __finally { ... }` does.  Dispatch
    // compares `Begin <= Pc < End`, so such an entry can never be selected; it
    // is fully decoded but describes no region, which is exactly what a partial
    // scope means here.  Beside scopes that do guard code it says nothing of
    // the function, and goes with a note.
    const bool GuardsNothing = BeginRVA == EndRVA;
    if (GuardsNothing) {
      va_t Point = 0;
      if (!addCodeRVA(Img, BeginRVA, Point)) {
        diagnose(F, ExceptionParseStatus::Malformed,
                 "SEH empty guarded range address overflows");
        continue;
      }
      Scope.GuardedRange = {Point, Point};
      Scope.ParseStatus = ExceptionParseStatus::Partial;
    } else {
      auto Range = checkedCodeRange(Img, BeginRVA, EndRVA);
      if (!Range || (!F.CodeRange.contains(*Range) &&
                     !isCoveredByRuntimeFunction(Img, *Range))) {
        diagnose(F, ExceptionParseStatus::Malformed,
                 "SEH guarded range [0x" +
                     llvm::utohexstr(Range ? Range->Begin : va_t(BeginRVA)) +
                     ", 0x" +
                     llvm::utohexstr(Range ? Range->End : va_t(EndRVA)) +
                     ") is not covered by unwind information");
        continue;
      }
      Scope.GuardedRange = *Range;
    }
    if (JumpRVA == 0) {
      Scope.Kind = SEHScopeKind::Finally;
      if (FilterRVA == 0 ||
          !addCodeRVA(Img, FilterRVA, Scope.FilterOrFinallyVA) ||
          !isExecutableAddress(Img, Scope.FilterOrFinallyVA)) {
        Scope.ParseStatus = ExceptionParseStatus::Malformed;
        diagnose(F, ExceptionParseStatus::Malformed,
                 "invalid SEH finally target");
        continue;
      }
      Scope.HandlerVA = Scope.FilterOrFinallyVA;
    } else {
      Scope.Kind =
          FilterRVA == 1 ? SEHScopeKind::CatchAll : SEHScopeKind::Filter;
      if (FilterRVA > 1 &&
          (!addCodeRVA(Img, FilterRVA, Scope.FilterOrFinallyVA) ||
           !isExecutableAddress(Img, Scope.FilterOrFinallyVA))) {
        Scope.ParseStatus = ExceptionParseStatus::Malformed;
        diagnose(F, ExceptionParseStatus::Malformed,
                 "invalid SEH filter target");
        continue;
      }
      if (Scope.Kind == SEHScopeKind::Filter &&
          isAArch64ConstantTrueFilter(Img, Scope.FilterOrFinallyVA)) {
        Scope.NormalizedFilterVA = Scope.FilterOrFinallyVA;
        Scope.Kind = SEHScopeKind::CatchAll;
        Scope.FilterOrFinallyVA = 0;
      }
      if (!addCodeRVA(Img, JumpRVA, Scope.HandlerVA) ||
          !isExecutableAddress(Img, Scope.HandlerVA)) {
        Scope.ParseStatus = ExceptionParseStatus::Malformed;
        diagnose(F, ExceptionParseStatus::Malformed,
                 "invalid SEH handler target");
        continue;
      }
      Scope.ContinuationVA = Scope.HandlerVA;
    }
    if (GuardsNothing)
      Empty.push_back(std::move(Scope));
    else
      Info.Scopes.push_back(std::move(Scope));
  }
  return true;
}

bool parseSEH(ExceptionFunction &F, const BinaryImage &Img) {
  SEHExceptionInfo Info;
  std::vector<SEHScopeRecord> Empty;
  if (!readScopes(F, Img, Info, Empty))
    return false;
  for (const SEHScopeRecord &Scope : Empty) {
    const std::string Note = "SEH scope at 0x" +
                             llvm::utohexstr(Scope.GuardedRange.Begin) +
                             " guards an empty range";
    if (Info.Scopes.empty())
      diagnose(F, ExceptionParseStatus::Partial, Note);
    else
      F.Diagnostics.push_back(Note);
  }
  if (Info.Scopes.empty())
    Info.Scopes = std::move(Empty);
  F.SEH = std::move(Info);
  return F.ParseStatus != ExceptionParseStatus::Malformed;
}

} // namespace neverd::coff_loader::detail

namespace neverd::coff_loader {

bool isEmptySEHFinally(const BinaryImage &Img, const ExceptionFunction &Parent,
                       va_t Entry) {
  if (!Parent.SEH || Parent.SEH->Scopes.empty() || !Parent.HandlerDataVA ||
      Parent.ParseStatus != ExceptionParseStatus::Complete ||
      (Parent.Personality != ExceptionPersonality::CSpecificHandler &&
       Parent.Personality != ExceptionPersonality::GSHandlerCheckSEH) ||
      Img.Format != BinaryFormat::COFF || Img.IsRelocatable ||
      !Img.BytePatchRanges.empty())
    return false;
  // Only a table with omitted rows can answer this question. Decode those
  // on demand, keeping empty ranges out of every active scope index.
  const auto Count = detail::readScalar<uint32_t>(Img, Parent.HandlerDataVA);
  if (!Count || *Count <= Parent.SEH->Scopes.size())
    return false;
  ExceptionFunction Probe;
  Probe.CodeRange = Parent.CodeRange;
  Probe.HandlerDataVA = Parent.HandlerDataVA;
  SEHExceptionInfo Info;
  std::vector<SEHScopeRecord> Empty;
  // The live table must still match the one the loader accepted. Compare
  // encoded fields, leaving later refinements of GuardedCodeEnd alone.
  auto SameScope = [](const SEHScopeRecord &A, const SEHScopeRecord &B) {
    return A.GuardedRange.Begin == B.GuardedRange.Begin &&
           A.GuardedRange.End == B.GuardedRange.End && A.Kind == B.Kind &&
           A.FilterOrFinallyVA == B.FilterOrFinallyVA &&
           A.HandlerVA == B.HandlerVA && A.ContinuationVA == B.ContinuationVA &&
           A.NormalizedFilterVA == B.NormalizedFilterVA &&
           A.ParseStatus == B.ParseStatus;
  };
  if (!detail::readScopes(Probe, Img, Info, Empty) ||
      Probe.ParseStatus != ExceptionParseStatus::Complete ||
      !llvm::equal(Info.Scopes, Parent.SEH->Scopes, SameScope))
    return false;
  return llvm::any_of(Empty, [&](const SEHScopeRecord &Scope) {
    return Scope.Kind == SEHScopeKind::Finally &&
           Scope.FilterOrFinallyVA == Entry &&
           Parent.ownsCode(Scope.GuardedRange.Begin);
  });
}

} // namespace neverd::coff_loader
