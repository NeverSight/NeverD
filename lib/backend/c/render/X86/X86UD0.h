//===- X86UD0.h - Render an encoded x64 UD0 --------------------*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// Render the x64 UD0 builtin or its byte-exact assembler equivalent.
//===----------------------------------------------------------------------===//

#ifndef NEVERD_LIB_BACKEND_C_RENDER_X86_X86UD0_H
#define NEVERD_LIB_BACKEND_C_RENDER_X86_X86UD0_H

#include "neverd/ir/high/HighIR.h"

#include <optional>
#include <string>

namespace llvm {
class CallBase;
class Function;
}

namespace neverd {

struct BinaryImage;
std::optional<std::string> x86UD0EntryBody(const BinaryImage *Image,
                                           const HighFunc &F);
std::optional<std::string> x86UD0EntryBody(Arch A, const llvm::Function &F);
std::string renderX86UD0Expression(const HighExpr &E);
std::optional<std::string> renderX86UD0Call(Arch A, const llvm::CallBase &Call);

} // namespace neverd

#endif // NEVERD_LIB_BACKEND_C_RENDER_X86_X86UD0_H
