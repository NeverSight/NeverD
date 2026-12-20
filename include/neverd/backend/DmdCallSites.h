//===- DmdCallSites.h - DMD landing-pad selection --------------*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// The part of DMD's address-form LSDA that a source call can enter.
/// Both source paths must agree on each possible destination and on the
/// enclosing actions still visible to the native personality.
///
//===----------------------------------------------------------------------===//

#ifndef NEVERD_BACKEND_DMDCALLSITES_H
#define NEVERD_BACKEND_DMDCALLSITES_H

#include "neverd/Common.h"
#include "neverd/loader/ExceptionFunction.h"
#include "neverd/loader/ExceptionPersonality.h"
#include "neverd/loader/LanguageEHItanium.h"
#include "neverd/loader/Limits.h"

#include "llvm/ADT/StringRef.h"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <map>
#include <optional>
#include <set>
#include <string>
#include <vector>

namespace neverd {

/// DMD's scanLSDA (druntime/src/rt/dwarfeh.d) searches for a handler in
/// phase one. In phase two a nested cleanup hides that handler until the
/// cleanup resumes the unwind. An outer row without an action or landing
/// lets a nonmatching exception pass. Other personalities have no such
/// ordering rule.
struct DmdCallSites {
  struct Scope {
    const ItaniumCallSite *Site = nullptr;
    unsigned Parent = 0;
    unsigned Last = 0;
    std::vector<unsigned> Filters;
    /// An unmatched catch can fall through to an outer catch or cleanup.
    /// A cleanup always receives control before any enclosing pad.
    std::vector<unsigned> Destinations;
  };

  va_t Entry = 0;
  /// Scope zero is the enclosing no-action row. Each other scope covers
  /// its own invocation and its descendants through Last, inclusive.
  std::vector<Scope> Scopes;
  std::map<unsigned, std::string> Classes;

  /// Zero denotes a proven pass-through. Outside the table DMD terminates.
  std::optional<unsigned> scopeAt(va_t PC) const {
    if (Scopes.empty() || !Scopes.front().Site->GuardedRange.contains(PC))
      return std::nullopt;
    auto After = std::upper_bound(
        Scopes.begin(), Scopes.end(), PC,
        [](va_t A, const Scope &S) { return A < S.Site->GuardedRange.Begin; });
    unsigned I = static_cast<unsigned>(After - Scopes.begin() - 1);
    while (I && !Scopes[I].Site->GuardedRange.contains(PC))
      I = Scopes[I].Parent;
    return I;
  }

  static std::optional<DmdCallSites> read(const ExceptionFunction &EH,
                                          std::string &Why) {
    auto Reject = [&](const char *Reason) -> std::optional<DmdCallSites> {
      Why = Reason;
      return std::nullopt;
    };
    if (EH.Personality != ExceptionPersonality::DmdPersonalityV0 ||
        !EH.Itanium || !EH.Itanium->IsCallSiteAddressForm ||
        EH.ParseStatus != ExceptionParseStatus::Complete ||
        EH.Itanium->ParseStatus != ExceptionParseStatus::Complete ||
        !EH.CodeRange.isValid())
      return Reject("an incomplete DMD call-site table");
    const ItaniumEHInfo &Table = *EH.Itanium;
    constexpr size_t Limit = limits::loader::kLSDAMaxRecords;
    if (Table.CallSites.empty() || Table.CallSites.size() > Limit ||
        Table.Actions.size() > Limit || Table.TypeTable.size() > Limit ||
        !Table.ExceptionSpecs.empty() ||
        Table.TypeTableEntryKind != ItaniumTypeTableEntryKind::OpaqueDescriptor)
      return Reject("an unsupported DMD action or type table");

    DmdCallSites Plan;
    Plan.Entry = EH.CodeRange.Begin;
    std::map<uint64_t, const ItaniumAction *> Actions;
    for (const auto &A : Table.Actions)
      if (!Actions.emplace(A.TableOffset, &A).second)
        return Reject("a duplicate DMD action");
    for (const auto &T : Table.TypeTable) {
      const llvm::StringRef Name(T.TypeName);
      // The only image text a generated assembler directive can name is
      // a D ClassInfo symbol with no quoting, operators or directives.
      if (!T.Index || T.Index > Limit || T.IsCatchAll ||
          (!T.TypeInfoVA && !T.TypeInfoSlotVA) ||
          Name.size() > limits::loader::kLSDAMaxTypeNameBytes ||
          !Name.starts_with("_D") || !Name.ends_with("7__ClassZ") ||
          Name.find_first_not_of("abcdefghijklmnopqrstuvwxyz"
                                 "ABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789_") !=
              llvm::StringRef::npos ||
          !Plan.Classes.emplace(static_cast<unsigned>(T.Index), T.TypeName)
               .second)
        return Reject("a DMD catch has no unique ClassInfo symbol");
    }
    // Bound the total work even if many sites share a long action chain.
    size_t Remaining = Limit;
    unsigned Parent = 0;
    for (const auto &Site : Table.CallSites) {
      const auto &Range = Site.GuardedRange;
      if (Site.CallSiteIndex || !Range.isValid() || !EH.ownsCode(Range))
        return Reject("a DMD call site lies outside its function");
      if (Plan.Scopes.empty()) {
        if (Site.LandingPadVA || Site.FirstActionOffset)
          return Reject("the DMD table has no enclosing no-action row");
        Plan.Scopes.push_back({&Site, 0, 0, {}, {}});
        continue;
      }
      if (!Site.LandingPadVA || !EH.ownsCode(Site.LandingPadVA) ||
          Range.Begin < Plan.Scopes.back().Site->GuardedRange.Begin ||
          !Plan.Scopes.front().Site->GuardedRange.contains(Range))
        return Reject("a DMD landing pad has no ordered protected range");
      const auto I = static_cast<unsigned>(Plan.Scopes.size());
      while (Parent &&
             Plan.Scopes[Parent].Site->GuardedRange.End <= Range.Begin) {
        Plan.Scopes[Parent].Last = I - 1;
        Parent = Plan.Scopes[Parent].Parent;
      }
      const auto &Outer = Plan.Scopes[Parent].Site->GuardedRange;
      if (!Outer.contains(Range) || (Parent && Outer.size() == Range.size()))
        return Reject("crossing or duplicate DMD protected ranges");
      auto &S = Plan.Scopes.emplace_back(Scope{&Site, Parent, I, {}, {I}});
      if (Parent && Site.FirstActionOffset) {
        const auto &Enclosing = Plan.Scopes[Parent].Destinations;
        if (Enclosing.size() > Remaining)
          return Reject("the nested DMD handler search exceeds its budget");
        Remaining -= Enclosing.size();
        S.Destinations.insert(S.Destinations.end(), Enclosing.begin(),
                              Enclosing.end());
      }
      std::set<uint64_t> Seen;
      for (auto Offset = Site.FirstActionOffset; Offset;) {
        const auto It = Actions.find(*Offset);
        if (!Remaining || It == Actions.end() || !Seen.insert(*Offset).second ||
            !It->second->isCatch() ||
            static_cast<uint64_t>(It->second->TypeFilter) > Limit)
          return Reject("a malformed DMD action chain");
        --Remaining;
        const auto Filter = static_cast<unsigned>(It->second->TypeFilter);
        if (!Plan.Classes.count(Filter))
          return Reject("a DMD action has no matching class");
        S.Filters.push_back(Filter);
        Offset = It->second->NextActionOffset;
      }
      Parent = I;
    }
    const auto Last = static_cast<unsigned>(Plan.Scopes.size() - 1);
    for (unsigned I = Parent; I; I = Plan.Scopes[I].Parent)
      Plan.Scopes[I].Last = Last;
    Plan.Scopes.front().Last = Last;
    return Plan;
  }
};

} // namespace neverd

#endif // NEVERD_BACKEND_DMDCALLSITES_H
