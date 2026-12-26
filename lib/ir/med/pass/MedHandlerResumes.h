//===- MedHandlerResumes.h - Where handlers resume a function --*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// The blocks by which the exception runtime resumes a function for its
/// termination handlers (MedBlockRole::HandlerResume).
///
//===----------------------------------------------------------------------===//

#ifndef NEVERD_IR_MED_PASS_MEDHANDLERRESUMES_H
#define NEVERD_IR_MED_PASS_MEDHANDLERRESUMES_H

#include "neverd/ir/med/MedIR.h"

namespace neverd {

/// Gives the runtime a block of its own ahead of each block a termination
/// handler's local unwind names (MedFunc::SEHHandlerUnwindTargets).  It
/// resumes the function there with registers of its own: the result register
/// holds what the unwind passed on, and the callee-saved ones what they held
/// where control left.  SSA construction defines them in the new block, and
/// merges them where ordinary flow enters the named block as well.
void splitSEHHandlerResumes(MedFunc &Func);

/// Removes the PHIs those entries brought in that merge nothing: every way in
/// holds one value, or the block defines the register before it reads it.
void foldSEHHandlerResumeJoins(MedFunc &Func);

} // namespace neverd

#endif // NEVERD_IR_MED_PASS_MEDHANDLERRESUMES_H
