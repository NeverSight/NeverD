//===- SPUInsertion.h - Cell SPU insertion shuffles ----------*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// Recognize a whole-word insertion in a straight-line run of instructions.
///
//===----------------------------------------------------------------------===//

#ifndef NEVERD_LIFT_SPU_SPUINSERTION_H
#define NEVERD_LIFT_SPU_SPUINSERTION_H

#include "neverd/ir/low/LowIR.h"

#include "llvm/ADT/ArrayRef.h"
#include "llvm/ADT/STLFunctionalExtras.h"

#include <cstdint>
#include <vector>

namespace neverd::spu {

/// A fresh reader for each basic block. Never replace the original lift:
/// executing a shuffle in isolation still needs its full byte controls.
class InsertionShuffles {
public:
  /// Feed one instruction in program order. Matches checks the current
  /// operations against the unmodified lift. A nonempty result is the
  /// shuffle's equivalent in this block, valid until the next read.
  llvm::ArrayRef<LowOp>
  read(va_t PC, uint32_t Word,
       llvm::function_ref<bool(llvm::ArrayRef<LowOp>)> Matches);

private:
  va_t Next = InvalidVA;
  unsigned Control = 0;
  unsigned ElementWords = 0;
  std::vector<LowOp> Scratch;
};

} // namespace neverd::spu

#endif // NEVERD_LIFT_SPU_SPUINSERTION_H
