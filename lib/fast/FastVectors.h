//===- FastVectors.h - Vector registers in one cell -------------*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// The cells of a vector register are eight bytes wide, since an instruction
/// may write no more of it than that. One of 64 bytes then takes eight cells,
/// and a function that computes with whole registers would have each of its
/// values cut into eight and joined again wherever a block ends, in its text
/// as in the work done for it. Which registers a function always writes whole
/// shows in its operations: it has each of those as one cell, as wide as what
/// it reads of the register.
///
//===----------------------------------------------------------------------===//

#ifndef NEVERD_LIB_FAST_FASTVECTORS_H
#define NEVERD_LIB_FAST_FASTVECTORS_H

#include "FastExplore.h"
#include "FastGraph.h"
#include "FastRegisters.h"

namespace neverd::fast {

/// The registers \p Function, of the blocks \p Graph has reached, has in one
/// cell each. Left in the cells of the ranges are a register that some
/// instruction leaves with only a part written; one with a number in its low
/// bytes that floating operations read; and, as other functions are told of
/// them by those cells, one that may carry an argument or a result between
/// functions, or that a call keeps the low bytes of.
VectorView vectorsHeldBy(const RegisterModel &Registers,
                         const ExploredFunction &Function,
                         const FunctionGraph &Graph);

} // namespace neverd::fast

#endif // NEVERD_LIB_FAST_FASTVECTORS_H
