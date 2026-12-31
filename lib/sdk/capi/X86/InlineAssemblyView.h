//===- InlineAssemblyView.h - F5 assembly spellings -----------*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// Display alternatives for one original x86 instruction. The C emitter's
/// text, constraints, source map and recompile input remain authoritative.
//===----------------------------------------------------------------------===//

#ifndef NEVERD_SDK_CAPI_X86_INLINEASSEMBLYVIEW_H
#define NEVERD_SDK_CAPI_X86_INLINEASSEMBLYVIEW_H

#include "neverd/Common.h"

#include "llvm/ADT/ArrayRef.h"
#include "llvm/ADT/StringRef.h"

#include <capstone/capstone.h>
#include <optional>
#include <string>

namespace neverd::sdk {
struct Session;

namespace x86 {

struct AssemblySpelling {
  std::string Source, Intel, ATT;
};

/// A separate printer: AT&T ordering must never reach the decoder that
/// supplies lifting, operand selection or the normal disassembly window.
class InlineAssemblyView {
public:
  InlineAssemblyView() = default;
  InlineAssemblyView(const InlineAssemblyView &) = delete;
  InlineAssemblyView &operator=(const InlineAssemblyView &) = delete;
  ~InlineAssemblyView();

  std::optional<AssemblySpelling> spell(Session &S,
                                        llvm::ArrayRef<va_t> Addresses,
                                        llvm::StringRef Line, bool Partial);

  /// Same instruction in AT&T syntax, borrowed until the next call.
  const cs_insn *att(Arch Target, va_t Address, llvm::ArrayRef<uint8_t> Bytes,
                     unsigned Id);

private:
  csh ATT = 0;
  cs_insn *Other = nullptr;
};

} // namespace x86
} // namespace neverd::sdk

#endif // NEVERD_SDK_CAPI_X86_INLINEASSEMBLYVIEW_H
