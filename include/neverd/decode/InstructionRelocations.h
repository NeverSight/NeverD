//===- InstructionRelocations.h - Relocations inside an instruction -*- C++
//-*-//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// The relocation fields the loader recorded inside one decoded instruction:
/// the addresses it resolved, which give a constant operand the provenance of
/// an address, and the scalar fields it left numbers.  Every lift of an
/// instruction passes them to Decoder::liftToLow, so that a relocated
/// immediate means the same address to the pipeline and to the C API.
///
//===----------------------------------------------------------------------===//

#ifndef NEVERD_DECODE_INSTRUCTIONRELOCATIONS_H
#define NEVERD_DECODE_INSTRUCTIONRELOCATIONS_H

#include "neverd/decode/Decoder.h"

#include <map>
#include <optional>
#include <vector>

namespace neverd {

struct BinaryImage;
struct RelocatedAddressField;

struct InstructionRelocations {
  std::vector<RelocatedAddressOperand> Addresses;
  std::vector<RelocatedScalarOperand> Scalars;
};

/// Walk a single immutable image. Nearby instructions usually need the
/// same lower bound or its immediate successor. A jump in either direction
/// can always seek again. Architecture-specific scalar fields are still
/// selected on every read.
class InstructionRelocationCursor {
public:
  explicit InstructionRelocationCursor(const BinaryImage &Image);
  bool hasAddressField(va_t At, unsigned Size);
  /// Whether hasAddressField() holds of any instruction of the image.
  bool hasAnyAddressField() const;
  InstructionRelocations read(const DecodedInsn &DI);

private:
  struct Cursor {
    using Fields = std::map<va_t, RelocatedAddressField>;
    const Fields &All;
    Fields::const_iterator Next;
    va_t From = 0;
    Fields::const_iterator seek(va_t At);
  };
  const BinaryImage &Img;
  Cursor Data, Code;
  /// Whether instructions hold halves of the addresses relocations name.
  const bool HoldsHalves;
};

/// The relocation fields inside \p DI, an instruction of \p Img.
InstructionRelocations instructionRelocations(const BinaryImage &Img,
                                              const DecodedInsn &DI);

/// How many relocated fields of \p Width bytes one instruction of \p A can
/// hold back to back, or std::nullopt when \p A has no such bound.  A longer
/// run of adjacent relocated fields lies in no instruction: it is data among
/// the code, such as the jump table MSVC places after an i386 function.
std::optional<unsigned> maxAdjacentRelocatedFields(Arch A, unsigned Width);

} // namespace neverd

#endif // NEVERD_DECODE_INSTRUCTIONRELOCATIONS_H
