//===- ARM64CxxCatch.h - Nested ARM64 FH3 catch frames --------*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// Ownership of Windows ARM64 FH3 funclets and continuations, including
/// a reference catch that constructs a second exception in the parent.
//===----------------------------------------------------------------------===//

#ifndef NEVERD_LOADER_COFF_ARM64CXXCATCH_H
#define NEVERD_LOADER_COFF_ARM64CXXCATCH_H

#include "neverd/loader/COFF/ARM64UnwindFrame.h"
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

/// The fixed dispatch table names a catch in the same FH3 group. Every
/// copy of its try, unwind and IP maps must agree with the parent's.
const ExceptionFunction *arm64CatchRecord(const BinaryImage &Image,
                                          const ExceptionFunction &Parent,
                                          va_t Entry);

/// The parent indexed by a catch's shared IP map. A synchronous table
/// may start at a throwing call well inside the parent.
const ExceptionFunction *arm64CatchParent(const BinaryImage &Image,
                                          const ExceptionFunction &Catch);

/// A nested group whose throws each recompute or reload the exception
/// address after constructing it. The two return paths of the first
/// catch are still proved independently at the actual return.
bool arm64ExplicitNestedCatch(const BinaryImage &Image,
                              const ExceptionFunction &Parent);

/// A local try in a catch can resume at the join of its ordinary and
/// exceptional exits. The containing funclet keeps its own SP and the
/// parent's nonvolatile X29 across the call.
std::optional<ARM64UnwindFrame>
arm64LocalCatchResume(const BinaryImage &Image, const ExceptionFunction &Owner,
                      va_t Source, va_t Target);

/// Validate the entire FuncInfo group, including the continuation in a
/// catch, the shared parent epilogue, and the alias of X0 across the BL.
std::optional<ARM64NestedCatch> arm64NestedCatch(const BinaryImage &Image,
                                                 const ExceptionFunction &EH);
} // namespace coff_loader
} // namespace neverd

#endif // NEVERD_LOADER_COFF_ARM64CXXCATCH_H
