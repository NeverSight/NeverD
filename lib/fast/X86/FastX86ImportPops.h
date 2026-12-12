//===- FastX86ImportPops.h - Header-declared stack cleanup ----*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// The stack adjustment declared for an i386 import, shared by the
/// build-time index and the runtime header reader.
///
//===----------------------------------------------------------------------===//

#ifndef NEVERD_LIB_FAST_X86_FASTX86IMPORTPOPS_H
#define NEVERD_LIB_FAST_X86_FASTX86IMPORTPOPS_H

#include "neverd/types/HeaderLibrary.h"
#include "neverd/types/LocalTypes.h"

#include "llvm/ADT/StringRef.h"

#include <cstdint>
#include <optional>

namespace neverd::fast {

/// Whether the convention has the callee take its arguments off the stack
/// (CallingConventions.def).
inline bool x86CalleeTakesArguments(types::CallingConvention Convention) {
  switch (Convention) {
#define NEVERD_CALLING_CONVENTION(Name, C, Rust, IDA, Wide, Pops)              \
  case types::CallingConvention::Name:                                         \
    return Pops;
#include "neverd/types/CallingConventions.def"
  }
  return false;
}

/// What a routine the header library \p Headers declares takes off: its
/// arguments, each in whole words, where its convention has it take them
/// all; nothing where the caller takes them. None for one that passes
/// leading arguments in registers, or a parameter of no known size.
inline std::optional<int> x86DeclaredPops(const types::TypeLibrary &Headers,
                                          const types::FunctionDef &Function) {
  if (!x86CalleeTakesArguments(Function.Convention) || Function.Variadic)
    return 0;
  if (Function.Convention != types::CallingConvention::Stdcall)
    return std::nullopt;
  uint64_t Bytes = 0;
  for (const types::Parameter &Param : Function.Params) {
    if (!Param.Type)
      return std::nullopt;
    // An array or a function as a parameter is passed by its address.
    uint64_t Size = 4;
    if (Param.Type->Kind != types::TypeExprKind::Array &&
        Param.Type->Kind != types::TypeExprKind::Function) {
      const std::optional<uint64_t> Known = Headers.sizeOf(*Param.Type);
      if (!Known || *Known == 0)
        return std::nullopt;
      Size = *Known;
    }
    Bytes += (Size + 3) & ~uint64_t(3);
  }
  return static_cast<int>(Bytes);
}

/// A declaration with an unknown adjustment still takes precedence over
/// any later header library. A known adjustment can be zero.
struct X86ImportDeclaration {
  bool Found = false;
  std::optional<int> Bytes;
};

X86ImportDeclaration x86ImportDeclaration(types::HeaderLibrary Library,
                                          llvm::StringRef Name);

} // namespace neverd::fast

#endif // NEVERD_LIB_FAST_X86_FASTX86IMPORTPOPS_H
