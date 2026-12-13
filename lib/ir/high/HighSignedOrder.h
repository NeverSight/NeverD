//===- HighSignedOrder.h - Order from subtraction flags --------*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// Recognize signed comparisons of the sign and overflow flags produced
/// by the same subtraction. Callers establish that both values are current.
//===----------------------------------------------------------------------===//

#ifndef NEVERD_IR_HIGH_HIGHSIGNEDORDER_H
#define NEVERD_IR_HIGH_HIGHSIGNEDORDER_H

#include "neverd/ir/high/HighIR.h"

namespace neverd {

ExprPtr signedOrderFromFlags(const ExprPtr &E);

} // namespace neverd

#endif // NEVERD_IR_HIGH_HIGHSIGNEDORDER_H
