//===- FrameRegisters.h - Where a frame's registers stand -----*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// Where the stack pointer and the frame pointer of a function stand in its
/// body, which is what debug information counts the places of variables from,
/// as call frame descriptions tell.
///
//===----------------------------------------------------------------------===//

#ifndef NEVERD_LOADER_FRAMEREGISTERS_H
#define NEVERD_LOADER_FRAMEREGISTERS_H

#include "neverd/Common.h"

#include "llvm/ADT/ArrayRef.h"
#include "llvm/ADT/DenseMap.h"

#include <cstdint>
#include <optional>

namespace neverd {

struct BinaryImage;
struct DwarfCIE;

/// A register and the bytes from it up to DWARF's canonical frame address,
/// from one offset in a function's code on.
struct FrameAddressRule {
  /// Its DWARF number.  None where an expression computes the address.
  std::optional<uint64_t> Register;
  int64_t Bytes = 0;
  uint64_t From = 0;
};

/// What each holds in the body of a function less the stack pointer the
/// function is entered with.
struct FrameRegisters {
  struct Held {
    /// The register's DWARF number.
    uint64_t Register;
    /// None where the descriptions do not tell, or it keeps no one distance.
    std::optional<int64_t> Displacement;
  };
  /// The canonical frame address, no register but the same everywhere in the
  /// function.
  std::optional<int64_t> FrameAddress;
  std::optional<Held> StackPointer;
  std::optional<Held> FramePointer;

  /// The one of \p Register, where it is one of the two.
  std::optional<Held> held(uint64_t Register) const {
    for (const std::optional<Held> &Known : {StackPointer, FramePointer})
      if (Known && Known->Register == Register)
        return Known;
    return std::nullopt;
  }
};

/// Where they stand in the function of \p Image at \p Entry by \p Rules for
/// its \p CodeBytes of code, the one it is entered with first.
FrameRegisters frameRegisters(const BinaryImage &Image, va_t Entry,
                              uint64_t CodeBytes,
                              llvm::ArrayRef<FrameAddressRule> Rules);

/// Reads them by the DWARF call frame instructions in an image or, on Apple's
/// systems, the compact unwind entry of a function.
class FrameRegisterReader {
public:
  /// \p Image must outlive the reader.
  explicit FrameRegisterReader(const BinaryImage &Image);

  /// Those of the function at \p Entry, none where the image does not
  /// describe it.
  FrameRegisters at(va_t Entry) const;

private:
  const BinaryImage &Image;
  /// The common entries of the frame descriptions by their offsets.
  llvm::DenseMap<uint64_t, const DwarfCIE *> CommonEntries;
};

} // namespace neverd

#endif // NEVERD_LOADER_FRAMEREGISTERS_H
