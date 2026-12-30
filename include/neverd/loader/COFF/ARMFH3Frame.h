//===- ARMFH3Frame.h - Microsoft ARM C++ frames ----------------*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// The FH3 record shared by a parent and its catches. A catch can resume
/// another catch in that group. Its own entry SP never replaces the parent's.
//===----------------------------------------------------------------------===//

#ifndef NEVERD_LOADER_COFF_ARMFH3FRAME_H
#define NEVERD_LOADER_COFF_ARMFH3FRAME_H

#include "neverd/loader/ExceptionFunction.h"

#include <cstdint>
#include <optional>
#include <vector>

namespace neverd {
struct BinaryImage;
struct ExceptionInfo;

namespace coff_loader {

/// Unique record starting at the given instruction. Overlapping records
/// with the same start cannot authorize a catch return.
const ExceptionFunction *armFH3Entry(const ExceptionInfo &Table, va_t Entry);
const ExceptionFunction *armFH3Catch(const BinaryImage &Image,
                                     const ExceptionFunction &Parent,
                                     va_t Entry);
const ExceptionFunction *armFH3Parent(const BinaryImage &Image,
                                      const ExceptionFunction &Catch);

struct ThumbFH3Frame {
  /// Incoming SP minus R7, including any word reserved by the guard helper.
  uint32_t StackBytes;
  /// Storage starting at R7, below the guard, saved registers and homes.
  uint32_t LocalBytes;
  /// Only the guarded variant calls the two out-of-line helpers.
  va_t SaveGuard;
  va_t CheckGuard;
  /// The two distinct instructions that release local storage and reload R7.
  va_t ReleaseStack;
  va_t RestoreR7;
};

/// Require a fixed R7 frame. The prologue, unwind codes, FH3 unwind state
/// pair and matching epilogue must describe the same storage.
std::optional<ThumbFH3Frame> thumbFH3Frame(const BinaryImage &Image,
                                           const ExceptionFunction &Parent);

/// A nested try in a catch resumes the catch itself. Check the caller of
/// that try and the stack on its resume path before introducing a root.
bool thumbFH3Continuation(const BinaryImage &Image,
                          const ExceptionFunction &Owner,
                          const ExceptionFunction &Source, va_t Target);

/// The source bridge needs a single FH3 state chain with all handler
/// reference slots inside the parent's locals.
std::optional<ThumbFH3Frame>
thumbFH3SourceFrame(const BinaryImage &Image, const ExceptionFunction &Parent);

/// Out-of-line cleanups and empty destructors without a pdata entry.
std::vector<va_t> thumbFH3LeafCallbacks(const BinaryImage &Image,
                                        const ExceptionFunction &Parent);

} // namespace coff_loader
} // namespace neverd

#endif // NEVERD_LOADER_COFF_ARMFH3FRAME_H
