//===- COFFException.cpp - PE exception personality orchestration --------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//

#include "neverd/loader/COFF/COFFException.h"

#include "../../RoutineSymbolScope.h"
#include "COFFExceptionDetail.h"

#include "neverd/loader/COFF/COFFDelphiEH.h"
#include "neverd/loader/DWARF/LSDA.h"
#include "neverd/loader/ExceptionInfo.h"
#include "neverd/loader/Limits.h"

#include "llvm/ADT/STLExtras.h"
#include "llvm/ADT/StringExtras.h"

#include <cstddef>
#include <cstdint>
#include <map>
#include <optional>
#include <set>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

namespace neverd::coff_loader {
namespace {

/// Decode the Itanium language-specific data area a mingw frame carries.
///
/// mingw-w64 keeps the Itanium C++ ABI's language semantics and reaches them
/// through Windows SEH: `.pdata` and `.xdata` describe the frame, and the
/// personality slot names `__gxx_personality_seh0`.  What follows the handler
/// in `.xdata` is not a Windows dialect at all -- GCC emits the same
/// `.gcc_except_table` record it would have put in its own section on ELF,
/// inline, right where the handler data begins.  So the record is read by the
/// decoder that already reads it everywhere else, and only where to start
/// differs.
///
/// The pointer bases are the ones an Itanium record can name.  There is no
/// `.eh_frame_hdr` here for `datarel` to mean anything against, so that base
/// stays zero and a record using it is reported as unresolved rather than
/// resolved against a guess.
bool parseMinGWLSDA(ExceptionFunction &F, const BinaryImage &Img) {
  if (F.HandlerDataVA == 0)
    return false;

  dwarf_eh::LSDAParseRequest Req;
  Req.LSDAVA = F.HandlerDataVA;
  Req.FunctionStart = F.CodeRange.Begin;
  Req.FunctionEnd = F.CodeRange.End;
  Req.Personality = F.Personality;
  Req.MaxRecords = detail::MaxLanguageRecords;

  dwarf_eh::PointerBases Bases;
  Bases.Func = F.CodeRange.Begin;
  if (const Section *Text = Img.getSectionByName(".text"))
    Bases.Text = Text->VA;

  dwarf_eh::LSDAParseResult Parsed = dwarf_eh::parseLSDA(Img, Req, Bases);
  for (const std::string &Diagnostic : Parsed.Diagnostics)
    F.Diagnostics.push_back(Diagnostic);
  if (!Parsed.Info) {
    detail::diagnose(F, ExceptionParseStatus::Partial,
                     "mingw Itanium LSDA at " +
                         llvm::utohexstr(F.HandlerDataVA) + " was not decoded");
    return false;
  }
  F.Itanium = std::move(*Parsed.Info);
  F.ParseStatus = mergeExceptionParseStatus(F.ParseStatus, Parsed.ParseStatus);
  return true;
}

struct ResolvedPersonality {
  va_t Address;
  std::string Name;
  ExceptionPersonality Kind;
};

using PersonalityNames = std::unordered_map<va_t, ResolvedPersonality>;

// A name and its classification belong to the address, not to any one
// frame. Inferences from a frame's language data stay out of this table.
const ResolvedPersonality &lookupPersonality(const BinaryImage &Img, va_t VA,
                                             PersonalityNames &Names) {
  auto [It, Added] = Names.try_emplace(VA);
  if (Added) {
    auto [Address, Name] = detail::resolvePersonality(Img, VA);
    const auto Kind = detail::classifyPersonality(Name);
    It->second = {Address, std::move(Name), Kind};
  }
  return It->second;
}

/// Personality addresses the image gives no name to but which are provably
/// mingw's Itanium routine.
///
/// A stripped PE keeps no symbol for `__gxx_personality_seh0`, so the routine a
/// frame installs cannot be classified by name -- and every mingw frame in the
/// image goes uninterpreted along with it.  What such a frame still carries is
/// its language data, and the record it holds is not something arbitrary bytes
/// read as: the decode has to complete, name call sites that all lie inside the
/// frame that declared them, and dispatch on a type.  That last part is the
/// proof rather than the guess.  Windows dispatches on a filter expression or a
/// `FuncInfo`, never on an Itanium type table, and `__gcc_personality_*` never
/// dispatches at all -- it is cleanup-only by construction.  So a type table
/// reached this way can only belong to the C++ routine.
///
/// One address serves every frame that installs it, so proving it once settles
/// the frames whose own data is cleanup-only and could not have proved it.
std::set<va_t> findUnnamedMinGWPersonalities(BinaryImage &Img,
                                             PersonalityNames &Names) {
  std::set<va_t> Proven;
  std::map<va_t, unsigned> Attempts;
  for (ExceptionFunction &F : Img.ExceptionMetadata.Functions) {
    if (F.PersonalityVA == 0 || F.HandlerDataVA == 0)
      continue;
    if (Proven.count(F.PersonalityVA))
      continue;
    unsigned &Tries = Attempts[F.PersonalityVA];
    if (Tries >= ::neverd::limits::loader::kCOFFExceptionMaxProofAttempts)
      continue;
    ++Tries;
    if (lookupPersonality(Img, F.PersonalityVA, Names).Kind !=
        ExceptionPersonality::Unknown)
      continue;

    ExceptionFunction Probe = F;
    if (!parseMinGWLSDA(Probe, Img) ||
        Probe.ParseStatus != ExceptionParseStatus::Complete || !Probe.Itanium ||
        Probe.Itanium->CallSites.empty())
      continue;
    if (Probe.Itanium->TypeTable.empty() || Probe.Itanium->isCleanupOnly())
      continue;
    if (llvm::all_of(Probe.Itanium->CallSites,
                     [&](const ItaniumCallSite &Site) {
                       return Site.GuardedRange.isValid() &&
                              F.CodeRange.contains(Site.GuardedRange);
                     }))
      Proven.insert(F.PersonalityVA);
  }
  return Proven;
}

bool functionOverlapsWanted(const ExceptionFunction &F,
                            const std::set<va_t> &Wanted) {
  if (Wanted.empty())
    return true;
  if (!F.CodeRange.isValid())
    return false;
  const auto At = Wanted.lower_bound(F.CodeRange.Begin);
  return At != Wanted.end() && F.CodeRange.contains(*At);
}

void finishLanguageDecode(ExceptionFunction &F) {
  F.DecodeProvenance->Language = {F.ParseStatus, std::move(F.Diagnostics)};
  F.rebuildParseSummary();
}

void decodeExceptionHandlers(BinaryImage &Img, std::set<va_t> Wanted,
                             PersonalityNames PersonalityCache) {
  Img.ExceptionMetadata.captureUnstructuredParseContributions();
  if (Wanted.empty())
    Wanted = Img.LoadOnlyFunctionEntries;
  // Only a restricted x64 load keeps runtime functions in reserve. Even
  // with all records present, decoding one handler can select another.
  const bool CanMaterialize =
      Img.Arch == Arch::X64 && !Img.COFFPDataRecords.empty();

  // A focused x64 load decodes the requested frame's pdata, but the handler
  // address may name a stripped GS wrapper with its own pdata record.  GS
  // inference needs that wrapper's exact code range before it can inspect its
  // calls.  Collect addresses first because materializing a pdata record may
  // reallocate ExceptionMetadata.Functions.
  if (CanMaterialize && !Wanted.empty()) {
    for (va_t Addr : Wanted)
      ensureX64RuntimeFunction(Img, Addr);
    std::set<va_t> HandlerEntries;
    for (const ExceptionFunction &F : Img.ExceptionMetadata.Functions)
      if (F.PersonalityVA != 0 && F.HandlerDataVA != 0 &&
          functionOverlapsWanted(F, Wanted))
        HandlerEntries.insert(F.PersonalityVA);
    for (va_t Addr : HandlerEntries)
      ensureX64RuntimeFunction(Img, Addr);
    // A C++ FuncInfo3 serves a group of functions: the one it belongs to and
    // each funclet the compiler emitted apart, every one with a pdata record
    // whose handler data names it, and its IP-to-state map covers them all.
    // A focused load holds only the wanted records, so parseFH3 would find
    // that code outside the group; materialize the records sharing a wanted
    // FuncInfo3 first, as a full load holds them.
    std::set<uint32_t> FuncInfos;
    for (const ExceptionFunction &F : Img.ExceptionMetadata.Functions)
      if (F.PersonalityVA != 0 && F.HandlerDataVA != 0 &&
          !F.LanguageTablesResolved && functionOverlapsWanted(F, Wanted))
        if (const auto FuncInfo = detail::fh3FuncInfoRVA(Img, F.HandlerDataVA))
          FuncInfos.insert(*FuncInfo);
    for (va_t Begin : detail::fh3GroupRecordBegins(Img, FuncInfos))
      ensureX64RuntimeFunction(Img, Begin);
    // Loading a runtime record can add symbols. Resolve names again in
    // that case, as for a decode with no preceding name refresh.
    PersonalityCache.clear();
  }

  std::unordered_map<va_t, ExceptionPersonality> InferredGS;
  // What the routine at each handler address delegates to, whether or not it
  // is a GS wrapper: every frame that installs an unnamed handler asks, and a
  // stripped image's CxxFrameHandler3 is one that thousands of frames share.
  std::unordered_map<va_t, std::optional<ExceptionPersonality>> GSWrapperBase;
  // Only a selected frame with a pending handler uses these image-wide
  // indexes. More frames can become wanted only through a decoded handler.
  const bool HasPendingHandler = llvm::any_of(
      Img.ExceptionMetadata.Functions, [&](const ExceptionFunction &F) {
        return !F.LanguageTablesResolved && F.PersonalityVA != 0 &&
               functionOverlapsWanted(F, Wanted);
      });
  // A full decode has already materialized all function symbols. A
  // focused decode may still add symbols when it finds extra bodies.
  std::optional<RoutineSymbolScope> Names;
  if (Wanted.empty())
    Names.emplace(Img);
  const std::set<va_t> UnnamedMinGW =
      HasPendingHandler ? findUnnamedMinGWPersonalities(Img, PersonalityCache)
                        : std::set<va_t>();
  // Refreshing names can select most of the image. Build the same groups
  // as a full load on the first FH3 query. A single selected frame can
  // scan directly without retaining an image-wide index.
  std::optional<detail::CxxFuncInfoGroups> CxxGroups;
  auto Groups = [&]() -> const detail::CxxFuncInfoGroups * {
    if (Wanted.size() == 1)
      return nullptr;
    if (!CxxGroups)
      CxxGroups = detail::buildCxxFuncInfoGroups(Img);
    return &*CxxGroups;
  };
  // Only an unnamed handler can need a primary frame lookup. The index
  // borrows records from Functions, which a focused load can grow.
  std::optional<detail::PrimaryFunctionByBegin> PrimaryByBegin;
  auto PrimaryFunctions = [&]() {
    if (!PrimaryByBegin)
      PrimaryByBegin = detail::indexPrimaryFunctionsByBegin(Img);
    return &*PrimaryByBegin;
  };

  bool Progress = true;
  while (Progress) {
    Progress = false;
    const size_t Count = Img.ExceptionMetadata.Functions.size();
    for (size_t I = 0; I < Count; ++I) {
      ExceptionFunction &F = Img.ExceptionMetadata.Functions[I];
      if (F.LanguageTablesResolved)
        continue;
      if (F.PersonalityVA == 0) {
        F.LanguageTablesResolved = true;
        continue;
      }
      if (!functionOverlapsWanted(F, Wanted))
        continue;

      // Native unwind faults and language-table faults have separate owners.
      // Later debug names may replace the latter without erasing the former.
      F.establishDecodeProvenance();
      F.ParseStatus = ExceptionParseStatus::Complete;
      F.Diagnostics.clear();
      const auto &Resolved =
          lookupPersonality(Img, F.PersonalityVA, PersonalityCache);
      va_t ResolvedVA = Resolved.Address;
      F.PersonalityName = Resolved.Name;
      F.Personality = Resolved.Kind;
      if (F.Personality == ExceptionPersonality::Unknown) {
        auto Cached = InferredGS.find(F.PersonalityVA);
        if (Cached != InferredGS.end()) {
          F.Personality = Cached->second;
          F.PersonalityName = getExceptionPersonalityName(Cached->second);
          ResolvedVA = F.PersonalityVA;
        } else if (std::optional<ExceptionPersonality> Inferred =
                       [&]() -> std::optional<ExceptionPersonality> {
                     if (F.HandlerDataVA == 0)
                       return std::nullopt;
                     auto [Base, Fresh] =
                         GSWrapperBase.try_emplace(F.PersonalityVA);
                     if (Fresh)
                       Base->second = detail::gsWrapperBasePersonality(
                           Img, F.PersonalityVA, PrimaryFunctions());
                     if (!Base->second)
                       return std::nullopt;
                     return detail::inferGSPersonality(F, Img, *Base->second);
                   }()) {
          F.Personality = *Inferred;
          F.PersonalityName = getExceptionPersonalityName(*Inferred);
          ResolvedVA = F.PersonalityVA;
          InferredGS.emplace(F.PersonalityVA, *Inferred);
        }
      }
      if (F.Personality == ExceptionPersonality::Unknown &&
          UnnamedMinGW.count(F.PersonalityVA)) {
        F.Personality = ExceptionPersonality::GxxPersonalitySEH0;
        F.PersonalityName = getExceptionPersonalityName(
            ExceptionPersonality::GxxPersonalitySEH0);
        ResolvedVA = F.PersonalityVA;
      }
      if (F.Personality == ExceptionPersonality::Unknown) {
        // An unknown personality is an incomplete decode only when the record
        // carries language data that went uninterpreted.  A hand-written
        // handler installed with an empty data slot -- the CRT emits several,
        // such as the ARM64 routine that steps over an unsupported `mrs` --
        // has nothing more in the image to read, so the record is as complete
        // as it will ever be and only the dispatch semantics are unnamed.
        // Every Windows dialect begins its language data with either a scope
        // count or a table pointer, so a leading zero word is an empty slot
        // under all of them.
        const bool HasLanguageData =
            F.HandlerDataVA != 0 &&
            detail::readScalar<uint32_t>(Img, F.HandlerDataVA).value_or(0) != 0;
        detail::diagnose(
            F,
            HasLanguageData ? ExceptionParseStatus::Partial
                            : ExceptionParseStatus::Complete,
            HasLanguageData
                ? "unknown Windows language personality"
                : "unknown Windows personality, installed with no language "
                  "data");
        finishLanguageDecode(F);
        F.LanguageTablesResolved = true;
        Progress = true;
        continue;
      }
      if (!detail::isExecutableAddress(Img, ResolvedVA))
        detail::diagnose(F, ExceptionParseStatus::Partial,
                         "resolved personality is not executable");

      switch (F.Personality) {
      case ExceptionPersonality::GSHandlerCheck:
        detail::parseGSCookie(F, Img, F.HandlerDataVA);
        break;
      case ExceptionPersonality::CSpecificHandler:
        detail::parseSEH(F, Img);
        break;
      case ExceptionPersonality::CxxFrameHandler3:
        detail::parseFH3(F, Img, Groups());
        break;
      case ExceptionPersonality::CxxFrameHandler4:
        detail::parseFH4(F, Img);
        break;
      case ExceptionPersonality::GSHandlerCheckSEH: {
        if (!detail::parseSEH(F, Img))
          break;
        std::optional<va_t> CookieVA = detail::sehGSCookieAddress(F, Img);
        if (!CookieVA) {
          detail::diagnose(F, ExceptionParseStatus::Malformed,
                           "GS SEH payload address overflows");
          break;
        }
        detail::parseGSCookie(F, Img, *CookieVA);
        break;
      }
      case ExceptionPersonality::GSHandlerCheckEH:
        if (detail::parseFH3(F, Img, Groups())) {
          if (F.HandlerDataVA > InvalidVA - sizeof(uint32_t))
            detail::diagnose(F, ExceptionParseStatus::Malformed,
                             "GS FH3 payload address overflows");
          else
            detail::parseGSCookie(F, Img, F.HandlerDataVA + sizeof(uint32_t));
        }
        break;
      case ExceptionPersonality::GSHandlerCheckEH4:
        if (detail::parseFH4(F, Img)) {
          if (F.HandlerDataVA > InvalidVA - sizeof(uint32_t))
            detail::diagnose(F, ExceptionParseStatus::Malformed,
                             "GS FH4 payload address overflows");
          else
            detail::parseGSCookie(F, Img, F.HandlerDataVA + sizeof(uint32_t));
        }
        break;
      case ExceptionPersonality::GxxPersonalitySEH0:
      case ExceptionPersonality::GccPersonalitySEH0:
      // Rust's windows-gnu std names rust_eh_personality itself as the
      // language handler, which hands GCC's SEH bridge the same record
      // (std's gcc.rs, _GCC_specific_handler).
      case ExceptionPersonality::RustEhPersonality:
        parseMinGWLSDA(F, Img);
        break;
      case ExceptionPersonality::DelphiExceptionHandler: {
        // Delphi's x86-64 compiler installs no registration record: it uses
        // the ordinary table mechanism and puts a `TExcData` scope array in
        // the handler data.  A frame whose array does not check out stays
        // Partial rather than being reported as fully understood, because a
        // Delphi `try` would then read as a function that installs a handler
        // and has none.
        if (F.HandlerDataVA == 0)
          break;
        std::string Reason;
        if (!parseDelphiScopeTable(Img, F, Reason))
          detail::diagnose(
              F, ExceptionParseStatus::Partial,
              "Delphi x64 scope table at " + llvm::utohexstr(F.HandlerDataVA) +
                  " was not decoded: " +
                  (Reason.empty() ? "it does not read as a TExcData" : Reason));
        break;
      }
      default:
        break;
      }
      finishLanguageDecode(F);
      F.LanguageTablesResolved = true;
      Progress = true;
      std::vector<va_t> ExtraBodies;
      if (!Wanted.empty() && F.Cxx) {
        for (const CxxTryBlock &Try : F.Cxx->TryBlocks) {
          for (const CxxCatchHandler &Handler : Try.Handlers) {
            if (Handler.HandlerVA != 0)
              ExtraBodies.push_back(Handler.HandlerVA);
          }
        }
        for (const CxxUnwindAction &Action : F.Cxx->UnwindMap) {
          if (Action.ActionVA != 0 && !F.CodeRange.contains(Action.ActionVA))
            ExtraBodies.push_back(Action.ActionVA);
        }
      }
      if (!Wanted.empty() && F.SEH) {
        for (const SEHScopeRecord &Scope : F.SEH->Scopes) {
          const va_t Filter = Scope.FilterOrFinallyVA;
          if (Filter && !F.CodeRange.contains(Filter))
            ExtraBodies.push_back(Filter);
        }
      }
      for (va_t Body : ExtraBodies) {
        if (!Wanted.insert(Body).second)
          continue;
        if (CanMaterialize && ensureX64RuntimeFunction(Img, Body)) {
          // A newly materialized primary can belong to an existing group.
          CxxGroups.reset();
          PrimaryByBegin.reset();
          Progress = true;
        }
      }
    }
  }
  // Cleanup-only FH3 lists `__wind` ActionVAs after language decode.
  // `--func` must materialize those pdata bodies so KnownCodeRanges covers
  // the far unwind cluster; slicing `.text` to the parent dropped them.
  if (CanMaterialize && !Wanted.empty()) {
    bool Added = true;
    while (Added) {
      Added = false;
      const size_t Count = Img.ExceptionMetadata.Functions.size();
      for (size_t I = 0; I < Count; ++I) {
        const ExceptionFunction &F = Img.ExceptionMetadata.Functions[I];
        if (!F.Cxx || !functionOverlapsWanted(F, Wanted))
          continue;
        std::vector<va_t> Actions;
        Actions.reserve(F.Cxx->UnwindMap.size());
        for (const CxxUnwindAction &Action : F.Cxx->UnwindMap) {
          if (Action.ActionVA != 0 && !F.CodeRange.contains(Action.ActionVA))
            Actions.push_back(Action.ActionVA);
        }
        for (va_t ActionVA : Actions) {
          if (!Wanted.insert(ActionVA).second)
            continue;
          if (ensureX64RuntimeFunction(Img, ActionVA))
            Added = true;
        }
      }
    }
  }
  Img.ExceptionMetadata.captureUnstructuredParseContributions();
  Img.ExceptionMetadata.rebuildParseSummary();
  Img.ExceptionMetadata.rebuildIndex();
}

} // namespace

void ensureExceptionHandlers(BinaryImage &Img, const std::set<va_t> &Entries) {
  decodeExceptionHandlers(Img, Entries, {});
}

void refreshExceptionHandlerNames(BinaryImage &Img) {
  PersonalityNames Named;
  std::set<va_t> Entries;
  Img.ExceptionMetadata.captureUnstructuredParseContributions();
  for (ExceptionFunction &F : Img.ExceptionMetadata.Functions) {
    if (!F.LanguageTablesResolved || !F.PersonalityVA ||
        F.model() != ExceptionModel::WindowsTable ||
        F.Personality != ExceptionPersonality::Unknown)
      continue;
    const auto Kind = lookupPersonality(Img, F.PersonalityVA, Named).Kind;
    if (Kind == ExceptionPersonality::Unknown ||
        Kind == ExceptionPersonality::None)
      continue;
    if (F.DecodeProvenance) {
      F.DecodeProvenance->Language = {};
      F.rebuildParseSummary();
    }
    F.LanguageTablesResolved = false;
    Entries.insert(Entries.end(), F.CodeRange.Begin);
  }
  if (!Entries.empty())
    decodeExceptionHandlers(Img, std::move(Entries), std::move(Named));
}

ExceptionHandlerState exceptionHandlerState(const BinaryImage &Img) {
  ExceptionHandlerState State;
  State.Functions = Img.ExceptionMetadata.Functions.size();
  for (const ExceptionFunction &F : Img.ExceptionMetadata.Functions)
    State.ResolvedPersonalities += F.PersonalityVA && F.LanguageTablesResolved;
  State.KnownCodeRanges = Img.KnownCodeRanges.size();
  State.Symbols = Img.Symbols.size();
  State.ParseStatus = Img.ExceptionMetadata.ParseStatus;
  return State;
}

void resolveExceptionHandlers(BinaryImage &Img) {
  ensureExceptionHandlers(Img, Img.LoadOnlyFunctionEntries);
}

} // namespace neverd::coff_loader
