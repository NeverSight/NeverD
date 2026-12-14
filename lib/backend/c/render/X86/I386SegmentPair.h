//===- I386SegmentPair.h - Unlocked CMPXCHG8B projection ----*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// The two source routes share the i386 register and segment constraints.
//===----------------------------------------------------------------------===//

#ifndef NEVERD_LIB_BACKEND_C_RENDER_X86_I386SEGMENTPAIR_H
#define NEVERD_LIB_BACKEND_C_RENDER_X86_I386SEGMENTPAIR_H

#include "neverd/Common.h"
#include "neverd/backend/llvm/X86/I386SegmentPair.h"

#include <optional>
#include <string>

namespace llvm {
class CallInst;
}

namespace neverd {
struct HighStmt;

bool isI386SegmentPair(const HighStmt &Load, const HighStmt &Compare,
                       const HighStmt &Store);
std::optional<I386SegmentPair> i386SegmentPairCall(Arch Architecture,
                                                   const llvm::CallInst &Call);

/// Body of a GNU statement expression. Old is a fresh name in its scope.
std::string
renderI386SegmentPair(I386SegmentPair Pair, const std::string &Address,
                      const std::string &Low, const std::string &High,
                      const std::string &Expected, const std::string &Old);

} // namespace neverd

#endif // NEVERD_LIB_BACKEND_C_RENDER_X86_I386SEGMENTPAIR_H
