//===- MedCatchReturns.h - Where a catch funclet returns --------*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//

/// \file
/// A Microsoft catch funclet returns the address its parent goes on at once
/// the catch is done. Translated C jumps to that continuation by a switch on
/// what the catch block returns, so it needs every address the block can
/// return.

#ifndef NEVERD_IR_MED_MEDCATCHRETURNS_H
#define NEVERD_IR_MED_MEDCATCHRETURNS_H

#include "neverd/Common.h"

#include <optional>
#include <vector>

namespace neverd {
struct MedFunc;
struct MedVar;

/// The constants that reach \p Value in \p Function through copies and
/// joins, ascending; none when anything else does, as a value it loads or
/// computes.
std::optional<std::vector<va_t>> constantsReaching(const MedFunc &Function,
                                                   const MedVar &Value);

/// The addresses \p Funclet returns, ascending: each return's value, through
/// copies and joins, to the constants that reach it. None when a return gives
/// anything else, as a value it loads or computes, or no value. A funclet that
/// never returns, as one that rethrows, returns none of them: empty.
std::optional<std::vector<va_t>> catchFuncletReturns(const MedFunc &Funclet);

} // namespace neverd

#endif // NEVERD_IR_MED_MEDCATCHRETURNS_H
