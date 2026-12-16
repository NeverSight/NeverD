//===- ARM64CxxCatch.h - Nested ARM64 FH3 catch frames --------*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// Evidence for a reference catch that constructs and throws a second
/// object in the parent frame. Both catch continuations are code addresses.
//===----------------------------------------------------------------------===//

#ifndef NEVERD_LOADER_COFF_ARM64CXXCATCH_H
#define NEVERD_LOADER_COFF_ARM64CXXCATCH_H

#include "neverd/loader/ExceptionFunction.h"

#include <cstdint>
#include <optional>

namespace neverd {
struct BinaryImage;

namespace coff_loader {
struct ARM64NestedCatch {
  va_t Parent = 0;
  va_t Catch = 0;
  va_t Inner = 0;
  va_t InnerResume = 0;
  va_t SharedReturn = 0;
  va_t AfterConstructor = 0;
  va_t Destructor = 0;
  uint64_t ObjectBelowFP = 0;
  uint64_t FPBelowSP = 0;
};

/// Validate the entire FuncInfo group, including the continuation in a
/// catch, the shared parent epilogue, and the alias of X0 across the BL.
std::optional<ARM64NestedCatch> arm64NestedCatch(const BinaryImage &Image,
                                                 const ExceptionFunction &EH);
} // namespace coff_loader
} // namespace neverd

#endif // NEVERD_LOADER_COFF_ARM64CXXCATCH_H
