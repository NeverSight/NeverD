//===- HighRuntimeEntries.h - Entries no jump names -------------*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// The addresses of a HighIR function that the exception runtime enters.  A
/// landing pad that only runs cleanups has no clause and no jump: a pass that
/// learns the entries of a body from its statements does not see it.
///
//===----------------------------------------------------------------------===//

#ifndef NEVERD_LIB_IR_HIGH_PASS_HIGHRUNTIMEENTRIES_H
#define NEVERD_LIB_IR_HIGH_PASS_HIGHRUNTIMEENTRIES_H

#include "neverd/ir/high/HighIR.h"
#include "neverd/loader/ExceptionEntryPoints.h"

#include <set>

namespace neverd {

/// Where the unwinder can resume \p Func after a call or a fault.
inline std::set<va_t> landingPads(const HighFunc &Func) {
  std::set<va_t> Pads;
  if (Func.ExceptionMetadata && Func.ExceptionMetadata->Itanium &&
      Func.ExceptionMetadata->Itanium->IsCallSiteAddressForm)
    for (const ItaniumCallSite &Site :
         Func.ExceptionMetadata->Itanium->CallSites)
      if (Site.LandingPadVA && Site.LandingPadVA != InvalidVA)
        Pads.insert(Site.LandingPadVA);
  return Pads;
}

/// The addresses of \p Func that the exception runtime enters, whether or not
/// a statement names them.
inline std::set<va_t> runtimeEntries(const HighFunc &Func) {
  std::set<va_t> Entries = Func.CxxContinuationTargets;
  // The loader enumerates only entries inside known code ranges. The
  // statement tree can also hold a landing pad with no owning range yet.
  // Keep its label wherever the source flow can enter it.
  Entries.merge(landingPads(Func));
  if (Func.ExceptionMetadata)
    visitExceptionEntryPoints(
        *Func.ExceptionMetadata,
        [&](va_t Address, ExceptionEntryKind) { Entries.insert(Address); });
  Entries.insert(Func.SEHHandlerUnwindTargets.begin(),
                 Func.SEHHandlerUnwindTargets.end());
  for (const MedSEHLocalUnwindExit &Exit : Func.SEHLocalUnwindExits)
    Entries.insert(Exit.Target);
  return Entries;
}

} // namespace neverd

#endif // NEVERD_LIB_IR_HIGH_PASS_HIGHRUNTIMEENTRIES_H
