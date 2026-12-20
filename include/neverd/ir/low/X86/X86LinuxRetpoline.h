//===- X86LinuxRetpoline.h - Linked Linux x86 dispatch -------*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//

#ifndef NEVERD_IR_LOW_X86_X86LINUXRETPOLINE_H
#define NEVERD_IR_LOW_X86_X86LINUXRETPOLINE_H

#include "neverd/Common.h"

#include "llvm/ADT/StringRef.h"

#include <optional>

namespace neverd {
struct BinaryImage;

/// A verified save/call/restore sequence. On amd64 the shared restore
/// can have its own symbol; on i386 it follows the call directly.
struct X86LinuxPreemptThunk {
  llvm::StringRef Scheduler;
  va_t Restore;
};

std::optional<X86LinuxPreemptThunk>
x86LinuxPreemptThunk(const BinaryImage &Image, va_t Entry,
                     va_t Branch = InvalidVA);

bool isX86LinuxPreemptDefinition(const BinaryImage &Image, va_t Entry,
                                 llvm::StringRef Name);

/// The full-width GPR a linked dispatch thunk writes over its own pushed
/// PC, optionally requiring that the decoded local call goes to Store.
std::optional<uint64_t> x86LinuxRetpolineRegister(const BinaryImage &Img,
                                                  va_t Site,
                                                  va_t Store = InvalidVA);
} // namespace neverd

#endif // NEVERD_IR_LOW_X86_X86LINUXRETPOLINE_H
