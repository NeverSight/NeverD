//===- CCompilerRuntime.h - Compiler runtime names in C ----*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// Shared name policy for compiler runtime definitions in a linked image.
//===----------------------------------------------------------------------===//

#ifndef NEVERD_LIB_BACKEND_C_CCOMPILERRUNTIME_H
#define NEVERD_LIB_BACKEND_C_CCOMPILERRUNTIME_H

#include "neverd/Common.h"
#include "neverd/libc/LibCNames.h"
#include "neverd/loader/BinaryImage.h"

#include "llvm/ADT/STLExtras.h"
#include "llvm/ADT/StringRef.h"

#include <optional>

namespace neverd {

/// An image-private copy of a double-word runtime helper. The C compiler
/// can introduce a call to that same helper while compiling its body.
/// In a whole program, leave the runtime name available to the compiler
/// and give the translated function and its callers their own identifier.
inline std::optional<va_t> privateDoubleWordRoutine(llvm::StringRef Name,
                                                    const BinaryImage *Image) {
  if (!Image || !Image->isELF() || Image->IsRelocatable ||
      !libc::returnsDoubleWord(Name, Image->getPointerSize()))
    return std::nullopt;
  const auto *Sym = Image->findSymbol(Name);
  if (!Sym || !Sym->IsFunc || !Sym->Addr || Sym->Origin != NameOrigin::Stated ||
      Image->findImportAt(Sym->Addr) || Image->findImportStubAt(Sym->Addr) ||
      llvm::any_of(Image->Exports, [&](const Export &E) {
        return !E.StaticOnly && E.Name == Name;
      }))
    return std::nullopt;
  return Sym->Addr;
}

} // namespace neverd

#endif // NEVERD_LIB_BACKEND_C_CCOMPILERRUNTIME_H
