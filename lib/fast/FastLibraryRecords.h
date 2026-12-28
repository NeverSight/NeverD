//===- FastLibraryRecords.h - Records library routines name -----*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// The named structures and unions the routines of an image's libraries take
/// and return pointers to, as the headers NeverD embeds declare them
/// (HeaderLibrary.h): `fopen` returns a `FILE *`, `fstat` takes a
/// `struct stat *`.
///
//===----------------------------------------------------------------------===//

#ifndef NEVERD_LIB_FAST_FASTLIBRARYRECORDS_H
#define NEVERD_LIB_FAST_FASTLIBRARYRECORDS_H

#include "FastRecordRows.h"

#include "llvm/ADT/ArrayRef.h"
#include "llvm/ADT/StringRef.h"

#include <cstdint>

namespace neverd {
struct BinaryImage;
} // namespace neverd

namespace neverd::fast {

/// The record a pointer points to, by a number of its name.
enum class RecordName : uint16_t {
  /// Nothing names one.
  None = 0,
  /// More than one was named, or one the code itself contradicts.
  Several = UINT16_MAX,
};

/// Whether \p Of is the name of one record.
constexpr bool namesRecord(RecordName Of) {
  return Of != RecordName::None && Of != RecordName::Several;
}

/// What two say of one pointer.
constexpr RecordName joined(RecordName A, RecordName B) {
  return A == B || B == RecordName::None ? A
         : A == RecordName::None         ? B
                                         : RecordName::Several;
}

/// How C declares a pointer to \p Of up to the variable's name: `FILE *`,
/// `struct stat *`, `HWND `. \p Of names one.
llvm::StringRef pointerTo(RecordName Of);

/// The records of the header libraries one image joins.
class LibraryRecords {
public:
  /// No library's.
  LibraryRecords() = default;
  explicit LibraryRecords(const BinaryImage &Image);

  struct Argument {
    RecordName Record;
    ArgumentKind Kind;
  };
  struct Routine {
    RecordName Result = RecordName::None;
    /// Whether Arguments are all it is passed (RecordRows::Routine).
    bool Complete = false;
    llvm::ArrayRef<Argument> Arguments;
  };
  /// What the first of the libraries to declare the routine \p Name says of
  /// it; nothing where none does.
  Routine find(llvm::StringRef Name) const;
  /// The record C declares a pointer to as \p Pointer (pointerTo), or None.
  RecordName named(llvm::StringRef Pointer) const;
  /// Whether the libraries say \p Of takes at least \p Bytes. One they only
  /// declare has nothing a program may read or write.
  bool holds(RecordName Of, uint64_t Bytes) const;

private:
  /// The libraries joined, in their order: one byte each, 1 + the library.
  /// An image joins two at most.
  uint8_t First = 0, Second = 0;
};

} // namespace neverd::fast

#endif // NEVERD_LIB_FAST_FASTLIBRARYRECORDS_H
