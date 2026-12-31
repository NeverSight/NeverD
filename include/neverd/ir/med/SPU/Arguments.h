//===- Arguments.h - SPU register arguments -------------------*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// Recover a single quadword when a source routine needs several words
/// of an argument register.
///
//===----------------------------------------------------------------------===//

#ifndef NEVERD_IR_MED_SPU_ARGUMENTS_H
#define NEVERD_IR_MED_SPU_ARGUMENTS_H

#include "llvm/ADT/ArrayRef.h"

namespace neverd {
struct MedFunc;
namespace spu {
/// Bind device stack and link words before observable local-store accesses.
void bindLocalRegisters(MedFunc &Func);
void recoverPackedArguments(llvm::MutableArrayRef<MedFunc> Functions);
} // namespace spu
} // namespace neverd

#endif // NEVERD_IR_MED_SPU_ARGUMENTS_H
