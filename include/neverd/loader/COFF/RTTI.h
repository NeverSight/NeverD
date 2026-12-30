//===- RTTI.h - Bounded MSVC runtime type evidence ------------*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// Reads primary x64 MSVC vftable and record exception type metadata.
/// Missing, malformed and unsupported layouts supply no type evidence.
///
//===----------------------------------------------------------------------===//

#ifndef NEVERD_LOADER_COFF_RTTI_H
#define NEVERD_LOADER_COFF_RTTI_H

#include "llvm/ADT/SmallVector.h"
#include "llvm/ADT/StringRef.h"

#include <cstdint>
#include <map>
#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace neverd {

struct BinaryImage;

namespace coff_loader {

/// The exact mangled type body of a primary vftable linker name. Secondary
/// vftables with a base-class path are deliberately not interpreted here.
inline std::optional<llvm::StringRef>
primaryVTableTypeName(llvm::StringRef Name) {
  if (!Name.consume_front("??_7") || !Name.consume_back("6B@") ||
      !Name.ends_with("@@") || Name.size() <= 2)
    return std::nullopt;
  return Name;
}

/// Returns the mangled type body, borrowing image bytes. This verifies the
/// complete-object locator, class hierarchy and self base descriptor before
/// using TypeDescriptor::name. It does not identify a function or its ABI.
std::optional<llvm::StringRef> readPrimaryVTableTypeName(const BinaryImage &Img,
                                                         uint64_t VTable);

/// Image-relative MSVC record exception metadata. This describes a type,
/// never the identity or ABI of a function referencing it.
struct ThrowInfoType {
  llvm::StringRef Name;
  uint32_t Qualifiers = 0;
  uint32_t CatchableCount = 0;

  bool operator==(const ThrowInfoType &) const = default;
};

/// Exact canonical linker spelling for a class/struct ThrowInfo record.
std::optional<ThrowInfoType> throwInfoTypeName(llvm::StringRef Name);

/// Validates the bounded, read-only ThrowInfo/catchable graph and its record
/// type descriptors. Unsupported scalar/virtual-base layouts remain unknown.
std::optional<ThrowInfoType> readThrowInfoType(const BinaryImage &Img,
                                               uint64_t Address);

/// The name a type descriptor holds, borrowing image bytes: MSVC's decorated
/// name, its leading dot included (`.H`, `.?AUE@@`), or another compiler's,
/// as Rust names its panic `rust_panic`. The runtime matches catches by it.
std::optional<llvm::StringRef> readTypeDescriptorName(const BinaryImage &Img,
                                                      uint64_t Address);

/// The sole type descriptor of an image-relative ARM32 throw of a
/// single word. A virtual base, a conversion, a copy callback or a
/// destructor makes the extent the runtime can read unknown.
std::optional<uint64_t> armWordThrowType(const BinaryImage &Img,
                                         uint64_t Address);

/// One type of a thrown object's catchable types, as an x64 CatchableType
/// states it.
struct X64CatchableType {
  uint32_t Properties = 0;
  uint64_t TypeDescriptor = 0;
  /// The descriptor's decorated name (readTypeDescriptorName).
  llvm::StringRef DecoratedName;
  /// Where the object of this type lies in the thrown one (a PMD).
  int32_t MemberDisplacement = 0;
  int32_t VBTableDisplacement = -1;
  int32_t VBEntryDisplacement = 0;
  uint32_t Size = 0;
  /// The copy constructor, or 0.
  uint64_t CopyFunction = 0;
};

/// A thrown type, as the x64 ThrowInfo `_CxxThrowException` reads states it:
/// what a translation must state again, with addresses, for the runtime of
/// another image.
struct X64ThrowInfo {
  uint32_t Attributes = 0;
  /// The thrown object's destructor, or 0.
  uint64_t Destructor = 0;
  std::vector<X64CatchableType> CatchableTypes;

  /// Code the runtime may call through this ThrowInfo, in record order.
  llvm::SmallVector<uint64_t, 4> callbacks() const {
    llvm::SmallVector<uint64_t, 4> Result;
    if (Destructor)
      Result.push_back(Destructor);
    for (const X64CatchableType &Type : CatchableTypes)
      if (Type.CopyFunction)
        Result.push_back(Type.CopyFunction);
    return Result;
  }
};

/// The vftables of the classes another object of the program can name
/// (`??_7` symbols outside an anonymous namespace), by address, with the
/// extent their entries give them: the words from the symbol that point to
/// code, up to the next symbol. The address of a class's vftable is its
/// identity, which a copy would not have.
std::map<uint64_t, std::pair<std::string, uint64_t>>
externalVFTables(const BinaryImage &Img);

/// Reads the ThrowInfo at \p Address and its catchable types, scalar,
/// pointer and record alike. A WinRT or pure (managed) throw, a catchable
/// type with properties the runtime gives no meaning to C, a forward
/// compatibility entry, or a record outside the image's read-only data has
/// no reading.
std::optional<X64ThrowInfo> readX64ThrowInfo(const BinaryImage &Img,
                                             uint64_t Address);

/// Image-relative x64, ARM64 and Thumb ThrowInfo for C source. Thumb
/// callbacks are stored as tagged RVAs. Return their instruction addresses
/// so they bind to declarations, whose C function pointers supply the tag.
std::optional<X64ThrowInfo> readMsvcThrowInfo(const BinaryImage &Img,
                                              uint64_t Address);

} // namespace coff_loader
} // namespace neverd

#endif // NEVERD_LOADER_COFF_RTTI_H
