//===- SEHGuardedRange.h - The code a __try guards -------------*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// A compiler may write several records of a scope table for one `__try`.
///
//===----------------------------------------------------------------------===//

#ifndef NEVERD_LOADER_COFF_SEHGUARDEDRANGE_H
#define NEVERD_LOADER_COFF_SEHGUARDEDRANGE_H

#include "neverd/loader/ExceptionFunction.h"

#include <cstddef>
#include <optional>
#include <vector>

namespace neverd {

/// The `__try` a record of a scope table belongs to.
struct SEHRecordTry {
  /// The first record of the `__try`, which stands for the others.
  size_t First = 0;
  /// The code its records guard together.
  ExceptionAddressRange Range;
};

/// The `__try` of each record of \p Owner's scope table; nullopt for a record
/// whose range is not code of one part of \p Owner.
///
/// Records with one filter or termination handler and one handler block are
/// one `__try` where their ranges cross: Clang ends a range past the return
/// address of its last call, where the next record may already begin. The
/// runtime meets each record on its own, so an exception from code two of them
/// share asks a filter that declines again, or runs a termination handler
/// again, which one `__try` does not. Records that take every exception from
/// one range to one handler block are one `__try` too: the first leaves the
/// others none.
std::vector<std::optional<SEHRecordTry>>
sehRecordTries(const ExceptionFunction &Owner, Arch TargetArch);

} // namespace neverd

#endif // NEVERD_LOADER_COFF_SEHGUARDEDRANGE_H
