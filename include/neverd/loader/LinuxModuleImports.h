//===- LinuxModuleImports.h - Kernel module references ---------*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// Undefined symbols used by allocated ELF sections. This describes the
/// relocation forms independently of any selected kernel or provider.

#ifndef NEVERD_LOADER_LINUXMODULEIMPORTS_H
#define NEVERD_LOADER_LINUXMODULEIMPORTS_H

#include "neverd/Common.h"

#include "llvm/ADT/ArrayRef.h"
#include "llvm/ADT/DenseMap.h"
#include "llvm/ADT/DenseSet.h"
#include "llvm/ADT/SmallVector.h"
#include "llvm/ADT/StringRef.h"
#include "llvm/Support/Error.h"

#include <cstdint>
#include <optional>
#include <utility>
#include <vector>

namespace neverd {
struct BinaryImage;

enum class LinuxModuleReference { Branch, Address, Other };

/// Common to module inspection and the supervisor linker for explicit
/// addends. An address alone does not establish a function or object type.
LinuxModuleReference linuxModuleReference(Arch ISA, uint32_t Type,
                                          int64_t Addend, bool Code);

/// A file-backed relocation site can carry flags in a metadata field.
/// Preserve the actual addend when applying the relocation.
struct LinuxModuleReferenceSite {
  llvm::StringRef Section, Symbol;
  uint64_t Offset, Size;
};
LinuxModuleReference linuxModuleReference(Arch ISA, uint32_t Type,
                                          int64_t Addend, bool Code,
                                          LinuxModuleReferenceSite Site);

/// An i386 text relocation can denote either a pointer or a memory access.
/// Decode from a sized function symbol in the original ELF. The index belongs
/// to one inspection or link, and borrows the module's raw bytes.
class LinuxI386ModuleReferences {
public:
  explicit LinuxI386ModuleReferences(const BinaryImage &Image) : Image(Image) {}
  llvm::Expected<LinuxModuleReference> classify(uint32_t Type, bool Code,
                                                uint64_t Offset,
                                                llvm::ArrayRef<uint8_t> Bytes);

  /// Whether a text field supplies an address value independently of its
  /// addend. Excludes the displacement of a memory access.
  bool isAddress(llvm::ArrayRef<uint8_t> Bytes, uint64_t Offset);

private:
  struct Function {
    uint32_t Begin, End;
    bool Ambiguous = false;
    bool Decoded = false;
  };
  const BinaryImage &Image;
  bool Indexed = false;
  llvm::DenseMap<const uint8_t *, std::vector<Function>> Functions;
  llvm::DenseSet<const uint8_t *> AddressFields;

  void indexFunctions();
};

struct LinuxModuleImport {
  llvm::StringRef Name;
  uint8_t Binding, Type;
  uint64_t Branches = 0, Addresses = 0, Other = 0;
};

/// One row per external name, sorted by name. Names borrow the image's
/// relocation metadata. Inspection does not link or execute the module.
llvm::Expected<std::vector<LinuxModuleImport>>
linuxModuleImports(const BinaryImage &Image);

/// The table's sh_info selects the section being patched. The symbol's
/// st_shndx selects a separate section, often unnamed in an STT_SECTION
/// relocation. Names are indexed by ELF section number and borrow Image.
struct LinuxModuleRelocationSections {
  llvm::SmallVector<llvm::StringRef, 0> Names;
  /// ELF section number to BinaryImage::Sections, UINT32_MAX for SHT_NULL.
  llvm::SmallVector<uint32_t, 0> ImageIndices;
  llvm::DenseMap<uint64_t, uint32_t> Targets; // table file offset -> sh_info

  /// Only i386 REL in allocated PROGBITS. Offsets are section-relative and
  /// the input bytes precede relocation of the mapped image.
  llvm::DenseMap<uint64_t, llvm::ArrayRef<uint8_t>> I386Fields;
  std::optional<int32_t> implicitAddend(uint64_t TableOffset, uint32_t Type,
                                        uint64_t Offset) const;
};
llvm::Expected<LinuxModuleRelocationSections>
linuxModuleRelocationSections(const BinaryImage &Image);

using LinuxModuleVersions =
    llvm::SmallVector<std::pair<llvm::StringRef, uint32_t>, 0>;

/// Read the module's imported symbol versions. The returned names borrow
/// the image's bytes. A name may occur in both version tables when both
/// records specify the same CRC. The limit applies to each table.
llvm::Expected<LinuxModuleVersions>
linuxModuleVersions(const BinaryImage &Image, uint32_t MaxEntries);
} // namespace neverd

#endif // NEVERD_LOADER_LINUXMODULEIMPORTS_H
