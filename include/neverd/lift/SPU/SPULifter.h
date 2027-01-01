//===- SPULifter.h - Cell SPU instruction lifting -------------*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// Classify physical transfers and lower SPU instructions to LowIR.
///
//===----------------------------------------------------------------------===//

#ifndef NEVERD_LIFT_SPU_SPULIFTER_H
#define NEVERD_LIFT_SPU_SPULIFTER_H

#include "neverd/ir/low/LowIR.h"
#include "neverd/lift/IntegerControl.h"

#include "capstone/capstone.h"

#include <vector>

namespace neverd::spu {

IntegerControl control(const cs_insn &I);
void lift(const cs_insn &I, std::vector<LowOp> &Ops);

} // namespace neverd::spu

#endif // NEVERD_LIFT_SPU_SPULIFTER_H
