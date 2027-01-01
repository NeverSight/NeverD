//===- FastCodeLabels.h - Places inside functions held as values -*- C++
//-*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// Tells whether a pointer a function loads may lead back into the function.
/// A program can jump to a place of its own by an address it keeps, as an
/// interpreter does by a table of its labels: where nothing holds such an
/// address, a pointer out of a table or an object names another function.
///
//===----------------------------------------------------------------------===//

#ifndef NEVERD_LIB_FAST_FASTCODELABELS_H
#define NEVERD_LIB_FAST_FASTCODELABELS_H

#include "FastImageNames.h"
#include "FastRegisters.h"

#include "neverd/Common.h"

#include "llvm/ADT/ArrayRef.h"

#include <mutex>
#include <vector>

namespace neverd {

struct BinaryImage;

namespace fast {

/// The addresses of code, other than where a listed function starts, that the
/// words of an image hold once it is loaded. Found when first asked for.
class CodeLabels {
public:
  CodeLabels(const BinaryImage &Image, const ListedNames &Functions)
      : Image(Image), Functions(Functions) {}

  /// Whether the address of a place in the function at \p Entry, other than
  /// its entry, may be a value: a word of the image holds it, or code of the
  /// function makes it. True where that is not known: the image has addresses
  /// it does not mark as such, no record says what the function's code is, or
  /// one of the places it is known to come to, \p Reached, is not in it, or
  /// the machine's code is not searched for the addresses it makes.
  bool mayLeadInto(va_t Entry, llvm::ArrayRef<va_t> Reached,
                   const RegisterModel &Registers) const;

private:
  void collect() const;

  const BinaryImage &Image;
  const ListedNames &Functions;
  mutable std::once_flag Once;
  /// Ascending.
  mutable std::vector<va_t> Labels;
};

} // namespace fast
} // namespace neverd

#endif // NEVERD_LIB_FAST_FASTCODELABELS_H
