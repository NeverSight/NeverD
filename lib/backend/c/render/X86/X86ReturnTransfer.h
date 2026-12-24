//===- X86ReturnTransfer.h - A RET's jump to its word in C ----*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// Shared HighC and LLVM C rendering of an x86 RET that pops a word other
/// than the caller's return address (Intrinsic::X86ReturnTransfer), and of
/// x64 code that goes on in a hybrid image's ARM64EC code.
//===----------------------------------------------------------------------===//

#ifndef NEVERD_LIB_BACKEND_C_RENDER_X86_X86RETURNTRANSFER_H
#define NEVERD_LIB_BACKEND_C_RENDER_X86_X86RETURNTRANSFER_H

#include "neverd/Common.h"

#include <cstdint>
#include <optional>
#include <string>
#include <vector>

namespace llvm {
class CallInst;
} // namespace llvm

namespace neverd {

/// A comment saying what the RET at \p Address does, whose popped word lies
/// \p Offset bytes from the caller's return address, then an inline-assembly
/// jump to \p Target, the C of that word.  The caller ends the path after it,
/// as the jump does.
std::string renderX86ReturnTransfer(va_t Address, int64_t Offset,
                                    const std::string &Target);

/// A comment saying that x64 code at \p Address goes on at \p Target, in a
/// hybrid image's ARM64EC code, then the same jump to it. The caller ends
/// the path after it.
std::string renderX86HybridTransfer(va_t Address, va_t Target);

/// The same for the LLVM route's inline-assembly call, whose one argument
/// \p Arguments renders.  None for any other call.
std::optional<std::string>
renderX86ReturnTransferCall(Arch A, const llvm::CallInst &Call,
                            const std::vector<std::string> &Arguments);

} // namespace neverd

#endif // NEVERD_LIB_BACKEND_C_RENDER_X86_X86RETURNTRANSFER_H
