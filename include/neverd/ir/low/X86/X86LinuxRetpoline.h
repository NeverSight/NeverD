//===- X86LinuxRetpoline.h - Linked Linux x86 dispatch -------*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//

#ifndef NEVERD_IR_LOW_X86_X86LINUXRETPOLINE_H
#define NEVERD_IR_LOW_X86_X86LINUXRETPOLINE_H

#include "neverd/Common.h"

#include <optional>

namespace neverd {
struct BinaryImage;

/// The full-width GPR a linked dispatch thunk writes over its own pushed
/// PC, optionally requiring that the decoded local call goes to Store.
std::optional<uint64_t> x86LinuxRetpolineRegister(const BinaryImage &Img,
                                                  va_t Site,
                                                  va_t Store = InvalidVA);
} // namespace neverd

#endif // NEVERD_IR_LOW_X86_X86LINUXRETPOLINE_H
