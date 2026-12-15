//===- PerCpuTemplate.h - Linked per-CPU offsets ---------------*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//

#ifndef NEVERD_LOADER_ELF_PERCPUTEMPLATE_H
#define NEVERD_LOADER_ELF_PERCPUTEMPLATE_H

#include "neverd/loader/BinaryImage.h"

namespace neverd {

/// A zero-based per-CPU template contains offsets, not flat addresses.
/// This only excludes inference by value. An explicit relocation still
/// owns the operand, and the template remains visible in the image.
inline bool isLinkedPerCpuOffset(const BinaryImage &Image, va_t Value) {
  if (!Image.LoadsAtLinkAddress || !Image.isELF())
    return false;
  const auto *S = Image.getSectionFor(Value);
  return S && !S->VA && S->Name == ".data..percpu" && S->isWritable() &&
         !S->isExecutable();
}

} // namespace neverd

#endif
