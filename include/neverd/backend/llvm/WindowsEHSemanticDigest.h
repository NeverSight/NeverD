//===- WindowsEHSemanticDigest.h - Source WinEH identity ----*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// Versioned, canonical semantic identities for reconstructable Windows
/// exception-language records.  These tokens bind an immutable loader graph
/// to the exact LLVM WinEH row that is later emitted for it.
///
//===----------------------------------------------------------------------===//

#ifndef NEVERD_BACKEND_LLVM_WINDOWSEHSEMANTICDIGEST_H
#define NEVERD_BACKEND_LLVM_WINDOWSEHSEMANTICDIGEST_H

#include "neverd/Common.h"

#include "llvm/MC/BinaryRewrite.h"

#include <cstdint>
#include <optional>

namespace neverd {

struct ExceptionFunction;

namespace windows_eh_semantics {

/// Canonical byte-stream schema used before SHA-256 domain separation.
inline constexpr uint32_t SemanticDigestSchemaVersion = 2;

/// Return the source-issued identity for one native SEH scope.  The digest
/// covers the complete ordered scope graph; Region identifies \p ScopeIndex
/// inside that graph and Clause is zero.  A table with two rows over one
/// range has an identity only with \p AllowRepeatedRanges: such rows nest by
/// their order, the earlier inside the later, which only the lowering for
/// printed C takes up (WindowsEHNativeCapability::SourceIRLowering).  So does
/// a table behind `__GSHandlerCheck_SEH`, only with \p AllowCookieCheck: its
/// identity covers the stack-cookie record too, so it is never the identity
/// of the same rows under `__C_specific_handler`.  And so does a table with a
/// row over a part of the code outside its primary range, only with
/// \p AllowFragments.
std::optional<llvm::mc_rewrite::RewriteWinEHSemanticToken>
getSEHScopeSemanticToken(const ExceptionFunction &EH, Arch TargetArch,
                         uint32_t ScopeIndex, bool AllowRepeatedRanges = false,
                         bool AllowCookieCheck = false,
                         bool AllowFragments = false);

/// Return the source-issued identity for one FH3 or FH4 catch clause.  The
/// digest covers the complete ordered FuncInfo graph, including its native
/// encoding; Region and Clause identify the selected try block and catch.
std::optional<llvm::mc_rewrite::RewriteWinEHSemanticToken>
getCxxCatchSemanticToken(const ExceptionFunction &EH, Arch TargetArch,
                         uint32_t TryBlockIndex, uint32_t CatchIndex);

/// Bind one PE32 registration unwind action to the complete checked FuncInfo
/// graph. Region identifies its source state and Clause is zero. A null action
/// has no cleanup funclet and cannot issue this token.
std::optional<llvm::mc_rewrite::RewriteWinEHSemanticToken>
getCxxCleanupSemanticToken(const ExceptionFunction &EH, Arch TargetArch,
                           uint32_t ActionIndex);

} // namespace windows_eh_semantics
} // namespace neverd

#endif // NEVERD_BACKEND_LLVM_WINDOWSEHSEMANTICDIGEST_H
