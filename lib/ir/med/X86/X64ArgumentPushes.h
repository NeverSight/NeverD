//===- X64ArgumentPushes.h - Counted stack arguments -----------*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// Prove a counted push sequence once for frame discovery and SSA construction.
//===----------------------------------------------------------------------===//

#ifndef NEVERD_LIB_IR_MED_X86_X64ARGUMENTPUSHES_H
#define NEVERD_LIB_IR_MED_X86_X64ARGUMENTPUSHES_H

#include "neverd/ir/low/LowIR.h"

#include "llvm/ADT/ArrayRef.h"
#include "llvm/ADT/STLFunctionalExtras.h"

#include <map>
#include <vector>

namespace neverd {
struct MedFunc;

class X64ArgumentPushes {
  struct Loop {
    unsigned Count;
    int Exit;
  };
  std::map<int, Loop> Loops;

public:
  void find(const LowFunc &Func, llvm::function_ref<bool(va_t)> AddressTaken);

  /// The linear frame scan must see all the words, including the last.
  llvm::ArrayRef<LowOp> frameOps(const LowBlock &Block,
                                 std::vector<LowOp> &Scratch) const;

  /// Materialize the same operations at the call before SSA assigns fresh
  /// versions to the pointer, the load, the flags and the stack pointer.
  void expand(MedFunc &Func) const;
};
} // namespace neverd

#endif // NEVERD_LIB_IR_MED_X86_X64ARGUMENTPUSHES_H
