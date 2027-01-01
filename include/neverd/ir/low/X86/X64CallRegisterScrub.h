//===- X64CallRegisterScrub.h - SysV exit register clearing -*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//

#ifndef NEVERD_IR_LOW_X86_X64CALLREGISTERSCRUB_H
#define NEVERD_IR_LOW_X86_X64CALLREGISTERSCRUB_H

#include "neverd/Common.h"

#include <optional>

namespace neverd {
struct BinaryImage;

/// The result contract determines which instructions must be present.
/// An integer return must preserve RAX. A void epilogue clears EAX with
/// the other call-used registers, after all x87 pops.
enum class X64ScrubResult { Cleared, Preserved };

/// Start of a complete x87, volatile GPR and XMM clearing sequence
/// immediately before a plain RET.
/// The caller establishes that no edge enters the middle of the sequence.
std::optional<va_t> x64CallRegisterScrub(const BinaryImage &Image, va_t Ret,
                                         X64ScrubResult Result);

std::optional<va_t> x64CallRegisterScrub(const BinaryImage &Image, va_t Ret);

} // namespace neverd

#endif // NEVERD_IR_LOW_X86_X64CALLREGISTERSCRUB_H
