//===- ARMCallObservations.h - ARM32 argument observations ------*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//

#ifndef NEVERD_IR_MED_ARM_ARMCALLOBSERVATIONS_H
#define NEVERD_IR_MED_ARM_ARMCALLOBSERVATIONS_H

#include "neverd/ir/med/MedIR.h"

#include <cstdint>
#include <set>

namespace neverd {

struct LowFunc;
struct TargetRegInfo;

/// Instructions that read a byte of the high return register in LowIR,
/// before register copies can take another register's SSA name.
std::set<va_t> integerHighWordReads(const LowFunc &F, const TargetRegInfo &TRI);

/// An observation belongs to one physical call. No prototype or rewritten
/// transfer can supply it. Bit I denotes the I-th ARM core argument word.
inline uint32_t armUnreadArgumentWords(const MedFunc &Func, const MedOp &Op) {
  if (Op.Opcode != NdOp::CALL || !Op.CallSiteId || !Op.NumInputs ||
      !Op.Inputs[0].isConst() || Op.SourceCallHint)
    return 0;
  const auto It = Func.CallUnreadRegisters.find(Op.CallSiteId);
  if (It == Func.CallUnreadRegisters.end() ||
      It->second.Target != Op.Inputs[0].ConstVal ||
      It->second.Instruction != Op.Addr || It->second.OriginSeq != Op.OriginSeq)
    return 0;
  return It->second.Families;
}

/// Direct calls whose physical continuation discards R1 before any use,
/// including an implicit argument of a later call.
std::set<va_t> armCallsWithUnreadHighResult(const LowFunc &Func,
                                            const MedFunc &Med);

} // namespace neverd

#endif // NEVERD_IR_MED_ARM_ARMCALLOBSERVATIONS_H
