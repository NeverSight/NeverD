//===- FastFixedAddresses.h - Numbers that are addresses ------*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// Which numbers in the code of an image that no loader moves are addresses.
///
//===----------------------------------------------------------------------===//

#ifndef NEVERD_LIB_FAST_FASTFIXEDADDRESSES_H
#define NEVERD_LIB_FAST_FASTFIXEDADDRESSES_H

#include "neverd/Common.h"

#include <cstdint>

namespace neverd {

struct BinaryImage;

namespace fast {

struct FunctionBody;
struct ImageNames;
class ValueGraph;

/// Code linked for one address holds the addresses of the image as it holds any
/// other number, and nothing in the file says which numbers they are: the
/// linker drops the relocations that said so. Two things still tell. One is
/// what the image has at the number: those that count, compare or mask are
/// small, or of a pattern people write, and seldom are where a string starts.
/// The other is what the function does: memory read or written at a number, or
/// counted from one, is the memory there.
class FixedAddresses {
public:
  /// Whether the numbers of \p Image have to be told apart this way. They do
  /// not where a loader may move it, whose addresses its instructions form or
  /// its relocations name, nor where the file kept a record of them.
  static bool apply(const BinaryImage &Image);

  FixedAddresses(const BinaryImage &Image, const ImageNames &Names);

  /// Whether \p Number is an address wherever it stands, by what the image has
  /// there: the start of a function, of an import's stub or of a string,
  /// or, the less likely another number is as large, any of its data.
  bool isAddress(uint64_t Number) const;

  /// Whether the image has memory at \p Number, which is then where a pointer
  /// that is given the number points. In the first page a null pointer does.
  bool isMapped(uint64_t Number) const;

  /// Says in \p Values of each number of the function read into \p Body that is
  /// an address that it is one, wherever the function uses the number.
  void mark(ValueGraph &Values, const FunctionBody &Body) const;

private:
  /// Whether memory at a varying distance from \p Number is counted from there:
  /// a small number may be the place of a field in what a pointer points to.
  bool isBase(uint64_t Number) const;

  const BinaryImage &Image;
  const ImageNames &Names;
  /// The image's memory, from its first byte to its last.
  uint64_t First = UINT64_MAX, Last = 0;
  unsigned AddressBytes;
};

} // namespace fast
} // namespace neverd

#endif // NEVERD_LIB_FAST_FASTFIXEDADDRESSES_H
