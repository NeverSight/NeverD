//===- LowToMedCallReturnDetail.h - Call result reads -------*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// What a read of a register after a call takes from it, shared by the
/// passes that model a call's results past its return register.
///
//===----------------------------------------------------------------------===//

#ifndef NEVERD_LIB_IR_MED_LOWER_LOWTOMEDCALLRETURNDETAIL_H
#define NEVERD_LIB_IR_MED_LOWER_LOWTOMEDCALLRETURNDETAIL_H

#include "neverd/ir/med/MedIR.h"

#include <algorithm>
#include <cstddef>
#include <set>
#include <vector>

namespace neverd {
struct X86LinuxCalls;
}

namespace neverd::lowtomed_detail {

void modelCallWideIntReturn(MedFunc &Func, Arch TheArch,
                            const std::set<va_t> *ForceI64Callees,
                            const LowFunc *SourceLow,
                            const X86LinuxCalls *LinuxCalls,
                            bool RegisterArguments);

/// Post-SSA rewrites must allocate beyond implicit definitions too. A
/// later call may kill a register without ever reading that version back.
inline int nextDefinitionVersion(const MedFunc &Func) {
  int Max = 0;
  for (const auto &C : Func.CallClobbers)
    Max = std::max(Max, C.Value.SSAVer);
  for (const auto &B : Func.Blocks) {
    for (const auto &Op : B.Ops) {
      Max = std::max(Max, Op.Output.SSAVer);
      for (const auto &V : Op.IntrinsicOutputs)
        Max = std::max(Max, V.SSAVer);
    }
    for (const auto &Phi : B.Phis)
      Max = std::max(Max, Phi.Output.SSAVer);
  }
  return Max + 1;
}

/// Whether \p Ops[\p At] reads a register only to keep the bytes a write of
/// its low bytes leaves, as a partial register write lowers: `t = R & mask`,
/// whose mask clears at least the low byte, then `u = t | v`, or `t = R[k:]`
/// then `u = concat(t, v)`, and `R = u` within the next few operations.
bool keepsUpperBytesOfWrite(const std::vector<MedOp> &Ops, size_t At);

/// The unique fallthrough without any other way in after a call. For an
/// invoke, the call's own instruction may emit trailing operations. With
/// \p AllowTerminalCall, also accept an ordinary call ending the block.
MedBlock *straightLineContinuation(MedFunc &Func, const MedBlock &Block,
                                   size_t At, bool AllowTerminalCall = false);

} // namespace neverd::lowtomed_detail

#endif // NEVERD_LIB_IR_MED_LOWER_LOWTOMEDCALLRETURNDETAIL_H
