//===- CxxRTTI.h - Reading C++ run-time type information --------*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// What the Itanium and Microsoft readers of run-time type information share:
/// reading words, strings and virtual table slots of the loaded image.
//===----------------------------------------------------------------------===//

#ifndef NEVERD_LIB_LOADER_CXX_CXXRTTI_H
#define NEVERD_LIB_LOADER_CXX_CXXRTTI_H

#include "neverd/loader/BinaryImage.h"
#include "neverd/loader/Cxx/CxxClasses.h"

#include "llvm/ADT/ArrayRef.h"
#include "llvm/ADT/StringRef.h"

#include <map>
#include <optional>
#include <set>
#include <string>
#include <unordered_set>
#include <vector>

namespace neverd::cxx_rtti {

/// The loaded image, read as run-time type information lays it out.
class ImageWords {
public:
  ImageWords(const BinaryImage &Image, const std::set<va_t> *ObjectStarts);

  const BinaryImage &image() const { return Image; }
  unsigned pointerBytes() const { return PointerBytes; }
  std::optional<uint64_t> unsignedAt(va_t At, unsigned Bytes) const;
  std::optional<int64_t> signedAt(va_t At, unsigned Bytes) const;
  std::optional<va_t> pointerAt(va_t At) const {
    return unsignedAt(At, PointerBytes);
  }
  /// The NUL-terminated text at \p At, at most \p Max bytes before it ends.
  std::optional<std::string> textAt(va_t At, size_t Max) const;
  /// The symbol the relocation at \p At binds, with the format's decoration
  /// removed; empty where none does.
  llvm::StringRef symbolAt(va_t At) const;
  /// The relocations of the image binding these symbols (undecorated), by
  /// the address they write. Relocatable objects have none.
  std::vector<std::pair<va_t, llvm::StringRef>>
  relocationsTo(llvm::ArrayRef<llvm::StringRef> Symbols) const;
  /// The virtual table slot at \p At: a function, or a symbol a relocation
  /// binds it to; none where the word is neither.
  std::optional<CxxVirtualSlot> slotAt(va_t At) const;
  /// The function slots from \p First on, up to the first word that is no
  /// slot, the start of another object, or \p Stop.
  std::vector<CxxVirtualSlot> slotsFrom(va_t First, va_t Stop) const;
  /// Every pointer-aligned word of the readable data sections, with its
  /// value: \p Visit(At, Value).
  template <typename Fn> void forEachDataWord(Fn &&Visit) const {
    for (const Section &S : Image.Sections) {
      if (S.isExecutable() || !S.isReadable() || S.isDebugInfo() ||
          S.Size < PointerBytes)
        continue;
      const va_t First = (S.VA + PointerBytes - 1) & ~va_t(PointerBytes - 1);
      for (va_t At = First; At - S.VA <= S.Size - PointerBytes;
           At += PointerBytes)
        if (const auto Value = pointerAt(At))
          Visit(At, *Value);
    }
  }

private:
  const BinaryImage &Image;
  unsigned PointerBytes = 0;
  bool Little = true;
  /// The words relocations and binds name a symbol for.
  std::map<va_t, llvm::StringRef> Bound;
  /// Every word a relocation, bind or base relocation writes.
  std::unordered_set<va_t> Relocated;
  /// Where objects start: no table's slots run past one.
  std::set<va_t> Starts;
};

std::vector<CxxClass> itaniumClasses(const ImageWords &Words);
std::vector<CxxClass> microsoftClasses(const ImageWords &Words);

} // namespace neverd::cxx_rtti

#endif // NEVERD_LIB_LOADER_CXX_CXXRTTI_H
