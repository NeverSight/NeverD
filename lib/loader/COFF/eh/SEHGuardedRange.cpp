//===- SEHGuardedRange.cpp - The code a __try guards ----------------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//

#include "neverd/loader/COFF/SEHGuardedRange.h"

#include "llvm/ADT/IntEqClasses.h"

#include <algorithm>
#include <map>
#include <tuple>

namespace neverd {
namespace {

bool isPartOf(const SEHScopeRecord &Scope, const ExceptionAddressRange &A,
              const ExceptionAddressRange &B) {
  if (A.contains(B) && B.contains(A))
    return Scope.Kind == SEHScopeKind::CatchAll;
  return A.overlaps(B) && !A.contains(B) && !B.contains(A);
}

} // namespace

std::vector<std::optional<SEHRecordTry>>
sehRecordTries(const ExceptionFunction &Owner, Arch TargetArch) {
  std::vector<std::optional<SEHRecordTry>> Tries;
  if (!Owner.SEH)
    return Tries;
  const std::vector<SEHScopeRecord> &Scopes = Owner.SEH->Scopes;
  std::vector<std::optional<ExceptionAddressRange>> Ranges;
  Ranges.reserve(Scopes.size());
  for (const SEHScopeRecord &Scope : Scopes)
    Ranges.push_back(getSemanticSEHGuardedRange(Scope, TargetArch, Owner));

  std::map<std::tuple<SEHScopeKind, va_t, va_t>, std::vector<size_t>> Alike;
  llvm::IntEqClasses Parts(static_cast<unsigned>(Scopes.size()));
  for (size_t I = 0; I < Scopes.size(); ++I) {
    if (!Ranges[I])
      continue;
    std::vector<size_t> &Others = Alike[{
        Scopes[I].Kind, Scopes[I].FilterOrFinallyVA, Scopes[I].HandlerVA}];
    for (size_t Other : Others)
      if (isPartOf(Scopes[I], *Ranges[Other], *Ranges[I]))
        Parts.join(static_cast<unsigned>(Other), static_cast<unsigned>(I));
    Others.push_back(I);
  }

  Tries.resize(Scopes.size());
  for (size_t I = 0; I < Scopes.size(); ++I)
    if (Ranges[I]) {
      const size_t First = Parts.findLeader(static_cast<unsigned>(I));
      std::optional<SEHRecordTry> &Try = Tries[First];
      if (!Try)
        Try = SEHRecordTry{First, *Ranges[I]};
      Try->Range = {std::min(Try->Range.Begin, Ranges[I]->Begin),
                    std::max(Try->Range.End, Ranges[I]->End)};
    }
  for (size_t I = 0; I < Scopes.size(); ++I)
    if (Ranges[I])
      Tries[I] = Tries[Parts.findLeader(static_cast<unsigned>(I))];
  return Tries;
}

} // namespace neverd
