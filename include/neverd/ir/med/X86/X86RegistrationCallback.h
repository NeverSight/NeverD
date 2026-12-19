//===- X86RegistrationCallback.h - Checked callback bodies -----*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//

#ifndef NEVERD_IR_MED_X86_X86REGISTRATIONCALLBACK_H
#define NEVERD_IR_MED_X86_X86REGISTRATIONCALLBACK_H

#include "neverd/ir/med/MedIR.h"

#include <map>

namespace neverd {
using RegistrationCatchIdentity = std::pair<uint32_t, uint32_t>;

/// The filter reports its decision in EAX even if the enclosing function
/// returns void. Match the exit to the owner of its exact instruction range.
bool isRegistrationSEHFilterReturn(const MedFunc &Function,
                                   const MedOp &Return);

/// Source block ownership for SEH callback CFGs, including unreachable tails
/// after checked nonlocal exits. The key's boolean distinguishes finally
/// entries from filters; ownership does not invent a reaching state.
std::optional<std::map<int, std::pair<va_t, bool>>>
registrationSEHCallbackOwners(const MedFunc &Function);

/// Project the authoritative LowIR invocation stacks onto exact MedIR ranges.
std::optional<std::map<int, RegistrationCatchIdentity>>
registrationCatchBlocks(const MedFunc &Function);
std::optional<std::vector<std::optional<RegistrationCatchIdentity>>>
registrationCatchParents(const MedFunc &Function);

/// The live catch containing each cleanup action, proved at every dispatch
/// that can execute it. A cleanup reached in conflicting invocations needs
/// separate native funclets and has no unique projection here.
std::optional<std::map<uint32_t, std::optional<RegistrationCatchIdentity>>>
registrationCleanupParents(const MedFunc &Function);

struct RegistrationCallbackStackCoordinate {
  va_t Entry = InvalidVA;
  int32_t Offset = 0;
};

/// The private stack coordinate of an entry or a checked nested catch resume.
std::optional<RegistrationCallbackStackCoordinate>
registrationCallbackStackCoordinate(const MedFunc &Func, const MedOp &Op);

/// Bind a private ESP definition to the current runtime-only callback entry.
/// A source-frame coordinate cannot stand in for this invocation's stack.
bool isRegistrationCallbackStackRoot(const MedFunc &Func, const MedOp &Op);

/// Whether the catch entry at \p Entry defines its own stack pointer as a
/// bound callback root, which a resume of that catch can then name.
bool hasRegistrationCallbackEntry(const MedFunc &Func, va_t Entry);

/// The ordinary CFG of one checked C++ catch. Every block belongs to that
/// invocation; ordinary exits are exact catch returns or nonreturning calls.
/// Ranges retain holes rather than claiming intervening native instructions.
struct RegistrationCallbackRegion {
  std::vector<ExceptionAddressRange> Ranges;
};

std::optional<RegistrationCallbackRegion>
registrationCallbackRegion(const MedFunc &Func, va_t Entry);

} // namespace neverd

#endif // NEVERD_IR_MED_X86_X86REGISTRATIONCALLBACK_H
