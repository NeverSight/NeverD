//===- SEHHandlerResume.h - Leaving a finally for its parent ----*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// A termination handler may leave by a local unwind into the function whose
/// scope it ends. Printed C runs the handler as a function of its own, which
/// has neither the frame nor the address the runtime routine takes. There the
/// handler returns the address instead, zero where it ends the ordinary way,
/// and the `__finally` that calls it goes on at that address. One nested in
/// another resumes the same function, so the handler around it hands the
/// address on.
//===----------------------------------------------------------------------===//

#ifndef NEVERD_LIB_BACKEND_LLVM_EH_SEHHANDLERRESUME_H
#define NEVERD_LIB_BACKEND_LLVM_EH_SEHHANDLERRESUME_H

#include "neverd/ir/med/MedIR.h"
#include "neverd/loader/BinaryImage.h"

#include <map>
#include <optional>
#include <set>

namespace llvm {
class IRBuilderBase;
class ReturnInst;
} // namespace llvm

namespace neverd::med_llvm_eh {

/// The address \p Handler resumes its parent at by operation \p OpIdx of
/// \p Block: a call of the authenticated local unwind import whose target is a
/// constant address in a function whose scope table names \p Handler, or a
/// termination handler that \p Handler is nested in, as a termination handler.
std::optional<va_t> sehHandlerResume(const BinaryImage &Image,
                                     const MedFunc &Handler,
                                     const MedBlock &Block, size_t OpIdx);

/// Every address \p Handler resumes a parent at, by its own calls or by those
/// of the termination handlers nested in it, whose bodies \p Bodies holds by
/// entry.
std::set<va_t> sehHandlerResumes(const BinaryImage &Image,
                                 const MedFunc &Handler,
                                 const std::map<va_t, const MedFunc *> &Bodies);

/// The return of a handler that resumes its parent at \p Target.
llvm::ReturnInst *returnHandlerResume(llvm::IRBuilderBase &Builder,
                                      va_t Target);

} // namespace neverd::med_llvm_eh

#endif // NEVERD_LIB_BACKEND_LLVM_EH_SEHHANDLERRESUME_H
