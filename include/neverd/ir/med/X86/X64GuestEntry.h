//===- X64GuestEntry.h - Native guest entry inputs -----------*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//

#ifndef NEVERD_IR_MED_X86_X64GUESTENTRY_H
#define NEVERD_IR_MED_X86_X64GUESTENTRY_H

#include "neverd/ir/med/MedIR.h"

#include "llvm/ADT/SmallVector.h"

namespace neverd {

struct BinaryImage;

/// Native guest inputs which still name the entry seed and have no C
/// parameter: full-width exchanges or the PVH code32 start-info pointer.
llvm::SmallVector<MedVar, 4> x64GuestEntryRegisters(const BinaryImage &Image,
                                                    const MedFunc &Func);

} // namespace neverd

#endif
