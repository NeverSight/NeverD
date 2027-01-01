//===- PipelineWideIntReturnDetail.h - Register-pair evidence ---*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// Checks the high-word carrier at every return before widening a function.
///
//===----------------------------------------------------------------------===//

#ifndef NEVERD_LIB_PIPELINE_PIPELINEWIDEINTRETURNDETAIL_H
#define NEVERD_LIB_PIPELINE_PIPELINEWIDEINTRETURNDETAIL_H

#include "llvm/ADT/STLFunctionalExtras.h"
#include "llvm/ADT/bit.h"

namespace neverd {
struct LowFunc;
struct MedFunc;
struct MedOp;
struct TargetRegInfo;

/// The bytes of each word of a register-pair result: a pointer's, but on the
/// AVR, whose register pairs are narrower than its addresses, a pair's.
unsigned pairResultWordBytes(const TargetRegInfo &TRI);

/// KnownPair authenticates a tail call or the common provider of two
/// checked Win32 calls at a shared exit. Other returns must compute
/// the high word or keep both words of a call accepted by ForwardsPair.
/// A declared pair can also return its two intact argument words.
/// Independent entries and unmodelled calls cannot supply a missing carrier.
bool returnsRegisterPairI64(
    const MedFunc &Func, const TargetRegInfo &TRI,
    llvm::function_ref<bool(const MedOp &)> KnownPair,
    bool ShiftReturnsInputOnZero = false,
    llvm::function_ref<bool(const MedOp &)> ForwardsPair = nullptr,
    bool DeclaredPair = false);

bool returnsRegisterPairI64(const MedFunc &Func, const TargetRegInfo &TRI);

/// A leaf adds two pairs of incoming integer argument words and delivers the
/// complete sum, including the carry from its low word, in the ABI result pair.
bool returnsDoubleWordSum(const MedFunc &Func, const TargetRegInfo &TRI);

/// Both ABI words of a leaf compute one double-word shift on every path.
bool returnsDoubleWordShift(const LowFunc &Low, const MedFunc &Med,
                            const TargetRegInfo &TRI, llvm::endianness Order);

} // namespace neverd

#endif
