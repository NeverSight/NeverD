//===- MedAVRDataAddress.h - AVR data addresses -----------------*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// AVR code reaches data memory through 16-bit data addresses, which lie
/// 0x800000 below their image addresses. The image address of a data address
/// moved by a constant is the image address moved alike where the 16-bit
/// move does not wrap: a stack address, as the stack does not wrap around
/// the data space, and a constant address indexed by a value too small to
/// wrap, as an array's element is.
///
//===----------------------------------------------------------------------===//

#ifndef NEVERD_LIB_IR_MED_PASS_AVR_MEDAVRDATAADDRESS_H
#define NEVERD_LIB_IR_MED_PASS_AVR_MEDAVRDATAADDRESS_H

#include "neverd/ir/med/MedIR.h"

#include "llvm/ADT/STLFunctionalExtras.h"

namespace neverd {

/// Rewrite \p Op, the image address 0x800000 + k + zext(lo16(S) + c) of a
/// data address taken from the stack pointer's value S and moved by a
/// constant c, as S + c + k. \p Def gives the operation that defines a
/// value, or null. True where \p Op changed.
bool foldAVRStackAddress(MedOp &Op,
                         llvm::function_ref<const MedOp *(const MedVar &)> Def);

/// Rewrite each image address 0x800000 + k + zext(x + c) in \p Func, of an
/// index x whose largest value moved by the constant c stays below 0x10000,
/// as (0x800000 + k + c) + zext(x), a new value numbered from \p NextVarId;
/// x - c moves by the 16-bit negation of c. \p Def gives the operation that
/// defines a value, as it was before the first rewrite.
void foldAVRIndexedDataAddresses(
    MedFunc &Func, Arch TheArch, int &NextVarId,
    llvm::function_ref<const MedOp *(const MedVar &)> Def);

} // namespace neverd

#endif // NEVERD_LIB_IR_MED_PASS_AVR_MEDAVRDATAADDRESS_H
