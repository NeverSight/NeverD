//===- FastResultBytes.h - How many bytes functions return -----*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// How many bytes of the integer result register the functions of an image
/// return there. What a function leaves in the register on its ways out says
/// it: a value it computed four bytes wide is an int, and one whose low byte
/// alone it wrote is a byte. A function that hands back what another one
/// returned returns as much as that one. Neither says it of a constant, which
/// a `return 0;` leaves in the register whatever the type, nor of a byte
/// widened to an int: there the callers say it, by how much of the result
/// they read.
///
//===----------------------------------------------------------------------===//

#ifndef NEVERD_LIB_FAST_FASTRESULTBYTES_H
#define NEVERD_LIB_FAST_FASTRESULTBYTES_H

#include "FastPropagation.h"

#include "llvm/ADT/ArrayRef.h"

#include <cstddef>
#include <cstdint>
#include <vector>

namespace neverd::fast {

/// How many bytes the result of a function has, as what it leaves in the
/// integer result register on its ways out shows it.
struct ResultShape {
  /// The most bytes of the register a way out wrote last, over what it merely
  /// still held: they are all of the result.
  uint8_t Low = 0;
  /// The most bytes of a value a way out computed, or read, as wide.
  uint8_t Whole = 0;
  /// How many it has by the others where no caller says it, or zero where
  /// there is none.
  uint8_t Usual = 0;
  /// One of them is no null pointer.
  bool Number = false;
  /// A way out hands back what nothing here says the width of, as what a call
  /// through a pointer returned.
  bool Open = false;

  /// A way out leaves a value, or a zero, that is of a type of \p Usually
  /// so many bytes, and may be of another.
  void leaves(unsigned Usually, bool Zero = false) {
    Number |= !Zero;
    Usual = Usual > Usually ? Usual : static_cast<uint8_t>(Usually);
  }
  /// The bytes it has whatever else is known, or zero.
  unsigned settled() const { return Low ? Low : Whole; }
  /// The bytes it has where callers read \p Read of it and the functions it
  /// hands back the result of return \p From: each zero where nothing says,
  /// as is the answer.
  unsigned bytes(unsigned Read, unsigned From) const;
};

/// Which functions return a pair that a caller observes. The first
/// \p Observed are read directly. Each function also hands back every
/// result in its list, where None denotes one that cannot be a pair.
std::vector<uint8_t> observedPairResults(const IndexLists &From,
                                         size_t Observed);

/// For each function, the bytes its result has by the code of the functions
/// alone, whoever calls them, or zero where that does not say it. \p From
/// lists the functions each one may hand back the result of, and \p Users is
/// that inverted.
std::vector<uint8_t> settledResultBytes(llvm::ArrayRef<ResultShape> Shapes,
                                        const IndexLists &From,
                                        const IndexLists &Users);

/// For each function, the bytes its result has, or zero where nothing says
/// it. \p Settled is what settledResultBytes() gave, and \p Read the most
/// bytes a caller reads of each result, zero where none says it.
std::vector<uint8_t> resultBytes(llvm::ArrayRef<ResultShape> Shapes,
                                 const IndexLists &From,
                                 const IndexLists &Users,
                                 llvm::ArrayRef<uint8_t> Settled,
                                 std::vector<uint8_t> Read);

} // namespace neverd::fast

#endif // NEVERD_LIB_FAST_FASTRESULTBYTES_H
