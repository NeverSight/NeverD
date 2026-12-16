//===- LowLandingPad.h - What a landing pad starts with ---------*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// Says which exceptional edges enter a landing pad with the state of the
/// call that threw.

#ifndef NEVERD_IR_LOW_LOWLANDINGPAD_H
#define NEVERD_IR_LOW_LOWLANDINGPAD_H

#include "neverd/ir/low/LowIR.h"

namespace neverd {

/// Whether \p Kind is an Itanium landing pad, which runs in the frame of the
/// function that holds it.
inline bool isItaniumLandingPad(ExceptionalEdgeKind Kind) {
  return Kind == ExceptionalEdgeKind::ItaniumCleanupPad ||
         Kind == ExceptionalEdgeKind::ItaniumCatchPad ||
         Kind == ExceptionalEdgeKind::ItaniumSpecPad;
}

/// Whether the exceptional edge \p Edge leaves \p From from the call that
/// ends it, whose preserved registers the unwinder restores for the pad: the
/// call the edge names, or for an Itanium pad, whose exceptions only calls
/// raise, the call each block of a call-site row ends with (CFGBuilder ends
/// a block at each call into a pad). A protected range names no one call.
inline bool unwindsFromBlockEndCall(const LowBlock &From,
                                    const ExceptionalEdge &Edge) {
  if (From.Ops.empty() || (From.Ops.back().Opcode != NdOp::CALL &&
                           From.Ops.back().Opcode != NdOp::INDIR_CALL))
    return false;
  if (Edge.SourceVA != InvalidVA)
    return From.Ops.back().Addr == Edge.SourceVA;
  return isItaniumLandingPad(Edge.Kind);
}

} // namespace neverd

#endif
