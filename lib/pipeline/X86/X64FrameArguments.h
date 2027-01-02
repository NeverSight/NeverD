//===- X64FrameArguments.h - Observed source arguments ---------*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// Frame-backed arguments of direct x86-64 ELF calls. These are observations
/// for C declarations, not recovered call contracts or memory effects.
//===----------------------------------------------------------------------===//

#ifndef NEVERD_LIB_PIPELINE_X86_X64FRAMEARGUMENTS_H
#define NEVERD_LIB_PIPELINE_X86_X64FRAMEARGUMENTS_H

#include "neverd/Common.h"

#include "llvm/ADT/STLFunctionalExtras.h"

#include <cstdint>
#include <map>
#include <set>

namespace neverd {
struct BinaryImage;
struct LowBlock;
struct LowFunc;
struct LowOp;
struct PipelineResult;

namespace pipeline_detail {

/// Reuse the direct-call observer's full coverage requirement. A callback
/// can see sites whose target will eventually be rejected. Only the targets
/// returned by the observer have complete, agreeing observations.
std::set<va_t> observeX64CallerFrames(
    const BinaryImage &Img, const PipelineResult &Result,
    const std::set<va_t> &Targets,
    llvm::function_ref<bool(const LowFunc &, const LowBlock &, const LowOp &)>
        Accept);

/// Source spelling only. Each candidate pairs an actual incoming register
/// with a closed set of uses in the callee. Keep it only if every observed
/// direct caller supplies the matching object or flag.
enum class FrameArgumentKind { FileStatus, Flag };
using FrameArguments = std::map<va_t, std::map<uint64_t, FrameArgumentKind>>;
void verifyFrameArguments(const BinaryImage &Img, const PipelineResult &Result,
                          FrameArguments &Candidates);

} // namespace pipeline_detail
} // namespace neverd

#endif // NEVERD_LIB_PIPELINE_X86_X64FRAMEARGUMENTS_H
