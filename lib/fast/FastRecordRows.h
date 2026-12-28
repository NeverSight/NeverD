//===- FastRecordRows.h - Records header prototypes point to ----*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// The named structures and unions the prototypes of a header library take
/// and return pointers to, as the table of FastLibraryRecords.h is made from
/// them: when NeverD is built, or, in a build that cannot run a program of its
/// own, when an image that joins the library is first read.
///
//===----------------------------------------------------------------------===//

#ifndef NEVERD_LIB_FAST_FASTRECORDROWS_H
#define NEVERD_LIB_FAST_FASTRECORDROWS_H

#include "neverd/types/HeaderLibrary.h"

#include <cstdint>
#include <string>
#include <vector>

namespace neverd::types {
class TypeLibrary;
} // namespace neverd::types

namespace neverd::fast {

/// What a prototype says of one of its parameters.
enum class ArgumentKind : uint8_t {
  /// One integer register holds it: a pointer, or an integer no wider.
  Register,
  /// It is a floating number.
  Floating,
  /// It is an integer of 64 bits where addresses have 32.
  Wide,
  /// It is anything else, as a record passed by value.
  Other,
};

/// What one header library says of the records its routines take and return
/// pointers to.
struct RecordRows {
  struct Record {
    /// How C declares a pointer to it, up to the variable's name: `FILE *`,
    /// `struct stat *`, `HWND `.
    std::string Pointer;
    /// The bytes it takes, zero where the library only declares it.
    uint64_t Bytes = 0;
  };
  struct Argument {
    ArgumentKind Kind = ArgumentKind::Other;
    /// The record it points to, as 1 + its index in Records, or zero.
    uint16_t Record = 0;
    bool operator==(const Argument &Other) const = default;
  };
  struct Routine {
    std::string Name;
    /// As Argument::Record, of what it returns.
    uint16_t Result = 0;
    std::vector<Argument> Arguments;
  };
  std::vector<Record> Records;
  /// Every prototype of the library, by name, and after them the routines of
  /// the C library its headers leave out that take such a pointer.
  std::vector<Routine> Routines;
};

/// Reads \p Headers, the library \p Of. A record has one name there, whichever
/// its prototypes call it by: the name programs do, a typedef's or the
/// record's own, rather than one with the underscores of an implementation's
/// own names.
RecordRows recordRows(types::HeaderLibrary Of,
                      const types::TypeLibrary &Headers);

} // namespace neverd::fast

#endif // NEVERD_LIB_FAST_FASTRECORDROWS_H
