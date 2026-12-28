//===- CompressedSections.h - Expand compressed ELF sections ---*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// Distribution debug packages and `-gz` builds store an ELF file's DWARF
/// sections compressed (SHF_COMPRESSED, zlib or zstd).  The LLVM NeverD links
/// may lack the decompressors its DWARF reader needs, so the DWARF loader
/// hands it a copy of the file whose compressed sections are expanded.
///
//===----------------------------------------------------------------------===//

#ifndef NEVERD_DEBUG_COMPRESSEDSECTIONS_H
#define NEVERD_DEBUG_COMPRESSEDSECTIONS_H

#include "llvm/ADT/ArrayRef.h"
#include "llvm/ADT/StringRef.h"
#include "llvm/Support/MemoryBuffer.h"

#include <cstdint>
#include <memory>
#include <mutex>
#include <vector>

namespace neverd {

/// A compressed section: how it is compressed, its bytes in the file and the
/// place in the copy that they expand into.
struct CompressedSection {
  uint32_t Type;
  llvm::ArrayRef<uint8_t> Payload;
  uint64_t At;
  uint64_t Size;
};

/// An ELF file whose compressed sections are expanded: the copy ends with
/// their bytes and their headers point at them, uncompressed, so a reader
/// finds the file otherwise as it was.  What only some readers want is
/// expanded when the first of them says that it reads it: until then its
/// bytes mean nothing.  The file expanded must still be there then.  A section
/// whose stream is broken reads as zeros, which describe nothing.
class ExpandedObject {
public:
  /// The sections one kind of reader alone wants.
  using Sections = std::vector<CompressedSection>;

  ExpandedObject(std::unique_ptr<llvm::WritableMemoryBuffer> Copy,
                 Sections Lines, Sections Locations)
      : Copy(std::move(Copy)), Lines(std::move(Lines)),
        Locations(std::move(Locations)) {}

  llvm::StringRef bytes() const {
    return {Copy->getBufferStart(), Copy->getBufferSize()};
  }

  /// Expands .debug_line and .debug_aranges, which a lookup of source lines
  /// and the declaring files of Go read.  Any thread may call it, at any time.
  void expandLines() const { expand(Lines, LinesExpanded); }
  /// Expands .debug_loclists and .debug_loc, which an attribute that refers to
  /// a list of locations reads.  Any thread may call it, at any time.
  void expandLocations() const { expand(Locations, LocationsExpanded); }

private:
  void expand(const Sections &Held, std::once_flag &Expanded) const;

  std::unique_ptr<llvm::WritableMemoryBuffer> Copy;
  Sections Lines, Locations;
  mutable std::once_flag LinesExpanded, LocationsExpanded;
};

/// The ELF file \p Bytes with every compressed section expanded.  Nothing
/// when no section is compressed, when \p Bytes are no ELF file, or when a
/// section cannot be expanded -- an unknown or unavailable compression, a
/// stream that does not hold the size its header states, or more than
/// limits::kMaxExpandedDebugSections in all.
std::unique_ptr<ExpandedObject> expandCompressedSections(llvm::StringRef Bytes);

} // namespace neverd

#endif // NEVERD_DEBUG_COMPRESSEDSECTIONS_H
