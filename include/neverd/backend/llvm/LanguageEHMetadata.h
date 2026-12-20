//===- LanguageEHMetadata.h - Lifted language EH markers -----*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// Markers attached to a lifted function whose exception behaviour was lowered
/// to native LLVM constructs rather than left in metadata.  The Windows models
/// have their own lossless schema in `WindowsEHMetadata.h`; the models here
/// need no schema of their own because what they recover is already spelled by
/// the IR itself — an `invoke` names the protected call and a `landingpad`
/// names the clauses — so all that remains to record is which model produced
/// it and how much of the table it accounted for.
///
//===----------------------------------------------------------------------===//

#ifndef NEVERD_BACKEND_LLVM_LANGUAGEEHMETADATA_H
#define NEVERD_BACKEND_LLVM_LANGUAGEEHMETADATA_H

#include "llvm/ADT/StringRef.h"

namespace neverd::language_eh_md {

/// Attached to a function whose Itanium LSDA became `invoke`/`landingpad`.
inline constexpr llvm::StringLiteral ItaniumAttachment("neverd.itanium.eh");

/// On a DMD source invocation, the original function entry, instruction
/// address and landing pad. The C bridge recovers the enclosing scopes from
/// the image. The innermost landing pad alone does not encode the search.
inline constexpr llvm::StringLiteral
    DmdCallAttachment("neverd.itanium.dmd.call");

/// A function attribute on a function whose LSDA names landing pads that did
/// not become `invoke`/`landingpad` (emitNativeItaniumEH refused the table):
/// its body keeps no handler, so a C projection would let every exception
/// pass where the original catches or cleans up. C leaves it out.
inline constexpr llvm::StringLiteral
    ItaniumUnloweredAttribute("neverd.itanium.unlowered");

/// Attached beside ItaniumAttachment: the entries of the LSDA's type table
/// that the landing pads' catch clauses name. Each operand is
/// `!{ptr <clause>, i64 <filter>, !"<symbol>"}`: the constant a `landingpad`
/// catch clause names (null for a catch of any exception), the positive
/// filter the action records give that entry, which the personality delivers
/// as the selector of a landing it takes, and the symbol of the type
/// descriptor the entry stands for ("" for a catch of any exception or a
/// descriptor with no symbol). A C projection, which runs no personality of
/// its own, needs both to state each pad's clauses.
inline constexpr llvm::StringLiteral
    ItaniumTypesAttachment("neverd.itanium.types");

/// Attached to a call of a function with ItaniumAttachment that no row of
/// its call-site table holds, where its personality ends the program when an
/// exception reaches such a call (terminatesOutsideCallSiteTable), and whose
/// callee may unwind (libc::imageCallMayUnwind). LLVM's own code generation
/// keeps that meaning, a call outside every invoke of a function with a
/// personality; a C projection calls it through the support routine with a
/// pad that ends the program.
inline constexpr llvm::StringLiteral
    ItaniumTerminateAttachment("neverd.itanium.terminate");

/// Transient marker used only while an emitted source CALL is matched back to
/// its native address.  Module emission removes it after every function body
/// and module-level EH finalizer have finished, before returning the module.
inline constexpr llvm::StringLiteral
    InternalSourceCallAttachment("neverd.internal.source-call");

/// Transient exact-occurrence marker for a MedIR RETURN carrying a recovered
/// separated C++ continuation.  The module finalizer consumes and removes it
/// before emit() returns; it is never part of the public LLVM IR contract.
inline constexpr llvm::StringLiteral InternalCxxContinuationReturnAttachment(
    "neverd.internal.cxx-continuation-return");

enum ItaniumOperand : unsigned {
  /// Personality symbol the function was given.
  Personality = 0,
  /// Landing pads the LSDA named that became a `landingpad`.
  LoweredPads = 1,
  /// Landing pads the LSDA named that could not be lowered, and so are
  /// reachable only through the decoded table.  Nonzero means this function's
  /// IR describes less than its table does.
  SkippedPads = 2,
  /// Calls the call-site table protected that became an `invoke`.
  LoweredCalls = 3,
  /// Emitted may-unwind calls covered by a nonzero landing-pad range.  A
  /// complete lowering has exactly this many invokes.
  RequiredProtectedCalls = 4,
  ItaniumOperandCount = 5,
};
static_assert(ItaniumOperandCount == 5);

} // namespace neverd::language_eh_md

#endif // NEVERD_BACKEND_LLVM_LANGUAGEEHMETADATA_H
