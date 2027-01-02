//===- ThumbSourceCalls.h - Evidence from Thumb callers -------*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// Observations for AAPCS32 source signatures, not changes to the ABI.
//===----------------------------------------------------------------------===//

#ifndef NEVERD_LIB_PIPELINE_ARM_THUMBSOURCECALLS_H
#define NEVERD_LIB_PIPELINE_ARM_THUMBSOURCECALLS_H

#include "neverd/Common.h"

#include "llvm/ADT/STLFunctionalExtras.h"

#include <cstddef>
#include <map>
#include <set>

namespace neverd {
struct BinaryImage;
class DebugContext;
struct LowBlock;
struct PipelineResult;
namespace pipeline_detail {
/// Visit confirmed direct BL sites, including callers omitted from a
/// single-function request. A false return invalidates all observations.
bool visitDirectThumbCalls(
    const BinaryImage &Image, llvm::function_ref<bool(va_t)> Matches,
    llvm::function_ref<void(va_t, const LowBlock &, size_t)> Visit);

/// Check whole-word replacement on every caller path, including across
/// forwarding returns. An escape or an unconfirmed edge vetoes the group.
bool thumbCallersDiscardResult(const BinaryImage &, const PipelineResult &,
                               const DebugContext *, const std::set<va_t> &);

struct ThumbBankSelector {
  va_t Step;
  unsigned Mask;
};

/// Check the split of a packed first argument at its callee and prove
/// the setup routine's callers discard its result.
std::set<va_t> discardedThumbSetups(const BinaryImage &, const PipelineResult &,
                                    const DebugContext *,
                                    const std::map<va_t, ThumbBankSelector> &);

/// For guarded walks, map entries to the step they call. Keep only those
/// whose step leaves its input address in R0 and whose callers discard it.
std::set<va_t> discardedThumbStreamResults(const BinaryImage &Image,
                                           const PipelineResult &Result,
                                           const std::map<va_t, va_t> &Actions);
} // namespace pipeline_detail
} // namespace neverd

#endif // NEVERD_LIB_PIPELINE_ARM_THUMBSOURCECALLS_H
