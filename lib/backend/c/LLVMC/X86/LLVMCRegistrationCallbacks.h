//===- LLVMCRegistrationCallbacks.h - PE32 frames as printed C --*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//

#ifndef NEVERD_LIB_BACKEND_C_LLVMC_X86_LLVMCREGISTRATIONCALLBACKS_H
#define NEVERD_LIB_BACKEND_C_LLVMC_X86_LLVMCREGISTRATIONCALLBACKS_H

#include "llvm/ADT/StringRef.h"

namespace llvm {
class Function;
class Module;
} // namespace llvm

namespace neverd::llvmc {

/// The attribute a registration frame of the source clone carries when
/// projectX86RegistrationFrames leaves it as the native lowering wrote it:
/// why C cannot state its callbacks.
inline constexpr llvm::StringLiteral RegistrationFrameRefusal =
    "neverd.llvmc.registration-frame-refusal";

/// Rewrites, in the private source clone \p Module, each `_except_handler3`
/// or `_except_handler4` frame the native x86 registration lowering wrote
/// into the form printed C states: its scope markers become the range
/// markers LLVM C reads, each filter a captured source filter, and each
/// termination handler a source helper given its flag and the parent storage
/// it reads. \p Only, the clone's selected function or null, follows its
/// replacement. A frame with any other shape stays as it was, marked with
/// RegistrationFrameRefusal.
void projectX86RegistrationFrames(llvm::Module &Module,
                                  const llvm::Function *&Only);

} // namespace neverd::llvmc

#endif
