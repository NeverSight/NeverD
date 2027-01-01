//===- FastImageBytes.h - Bytes an image never changes ----------*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// The bytes of an image that stay what the file gives them. The loader's
/// reads of immutable memory do not take every machine; where they do not,
/// the fast route reads such bytes itself.
///
//===----------------------------------------------------------------------===//

#ifndef NEVERD_LIB_FAST_FASTIMAGEBYTES_H
#define NEVERD_LIB_FAST_FASTIMAGEBYTES_H

#include "neverd/Common.h"

#include "llvm/ADT/ArrayRef.h"
#include "llvm/ADT/StringRef.h"
#include "llvm/ADT/bit.h"

#include <cstdint>
#include <optional>
#include <vector>

namespace neverd {

struct BinaryImage;

namespace fast {

/// Every address the loader writes at when it relocates \p Image,
/// ascending.
std::vector<va_t> relocatedAddresses(const BinaryImage &Image);

/// The \p Bytes at \p At of \p Image, no more than eight, as the file gives
/// them: they lie in a segment that is never writable, and the loader
/// writes nothing over them when it relocates the image. \p RelocatedAt
/// holds every address it writes at, ascending. With \p AmongCode set the
/// segment must also be executable, as the constants are that a compiler
/// keeps among the instructions that read them. With \p Writable set the
/// segment may be writable: the caller knows that nothing but the loader
/// writes there. Nothing where that does not hold.
std::optional<uint64_t> unrelocatedBytes(const BinaryImage &Image,
                                         llvm::ArrayRef<va_t> RelocatedAt,
                                         va_t At, unsigned Bytes,
                                         bool AmongCode = false,
                                         bool Writable = false);

/// The number the \p Bytes bytes at \p At of the object file \p Image hold,
/// where the program only reads them: no relocation writes there, or one that
/// the loader applied and that makes them the distance from there to code.
/// Nothing for a linked image.
std::optional<uint64_t> objectNumber(const BinaryImage &Image, va_t At,
                                     unsigned Bytes);

/// The address of code that a relocation puts into the slot at \p At of the
/// object file \p Image, where the program only reads it. Nothing for a linked
/// image.
std::optional<va_t> objectCodePointer(const BinaryImage &Image, va_t At);

/// A word that code keeps among its instructions.
struct CodeLiteral {
  uint64_t Bits = 0;
  /// Whether a relocation made it an address of the image.
  bool IsAddress = false;
};

/// The \p Bytes bytes at \p At among the code of \p Image, where
/// unrelocatedBytes() reads none: a relocation makes them an address of the
/// image, or writes close by, or \p Image is an object file and its
/// relocations leave them alone.
std::optional<CodeLiteral> relocatedLiteral(const BinaryImage &Image, va_t At,
                                            unsigned Bytes);

/// The characters of the string at \p At of \p Image: printable ones up to a
/// zero, at least four of them, in memory the image never changes. Of a string
/// far longer than the text quotes, its start. Empty where no string is, and
/// where code is, unless \p AmongCode says that data may lie there too, as the
/// read-only data of a firmware image does.
llvm::StringRef stringAt(const BinaryImage &Image, va_t At,
                         bool AmongCode = false);

/// The number the \p Bytes bytes at \p At of a linked image start with, where
/// the program may write there later: an address of the image itself, if the
/// loader makes the slot one. Nothing where the file holds no bytes.
std::optional<uint64_t> initialBytes(const BinaryImage &Image, va_t At,
                                     unsigned Bytes);

/// The addresses of a linked ELF image, ascending, that one relocation and
/// no other names, of the kind that starts the slot there at an address of
/// the image itself, as the loader's own table of relocation kinds has it.
/// Those of a console's module that its loader places as the system does.
/// Empty for any other image.
std::vector<va_t> relativeAddresses(const BinaryImage &Image);

/// The initial address in a linked ELF slot, accounting for relocation
/// overlap as in settledAddress(). The slot may be writable. This is evidence
/// of its initial use only and cannot replace a run-time load.
std::optional<uint64_t> initialAddress(const BinaryImage &Image,
                                       llvm::ArrayRef<va_t> RelocatedAt,
                                       llvm::ArrayRef<va_t> RelativeAt, va_t At,
                                       unsigned Bytes);

/// The address that the slot of \p Bytes bytes at \p At of a linked ELF
/// image, or of another that follows its conventions and has no format of its
/// own here, holds once the image is loaded, where nothing changes it after.
/// The slot lies in memory that is read-only by then, or that the linker
/// declares so (PT_GNU_RELRO). And the loader either writes nothing over it, so
/// that the file's bytes are the address, as in an executable linked for fixed
/// addresses; or starts it at an address of the image by a relative relocation,
/// which the loaded image holds. \p RelocatedAt is every address the loader
/// writes at and
/// \p RelativeAt what relativeAddresses() gives. Nothing where that does
/// not hold, and nothing for any other image.
std::optional<uint64_t> settledAddress(const BinaryImage &Image,
                                       llvm::ArrayRef<va_t> RelocatedAt,
                                       llvm::ArrayRef<va_t> RelativeAt, va_t At,
                                       unsigned Bytes);

/// The arguments a printf-family routine is passed past its fixed ones,
/// as the format it is passed names them.
struct FormatArguments {
  /// How many there are, and of those which are floating: bit I for the
  /// I-th. The others are integers and pointers.
  uint8_t Count = 0;
  uint64_t Floating = 0;
  /// Of those, by the same bits, the ones a conversion reads as a string
  /// (`%s`) and the ones it reads as a pointer to anything (`%p`).
  uint64_t Strings = 0;
  uint64_t Pointers = 0;
  unsigned floats() const { return llvm::popcount(Floating); }
  unsigned integers() const { return Count - floats(); }
};

/// What the format at \p At of \p Image names, where it is a string the
/// image never changes that the loader's strict reading of a C format reads
/// whole (cFormatArgumentTypes()); nothing where it is not.
std::optional<FormatArguments> formatArguments(const BinaryImage &Image,
                                               va_t At);

} // namespace fast
} // namespace neverd

#endif // NEVERD_LIB_FAST_FASTIMAGEBYTES_H
