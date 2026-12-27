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
/// finds the file otherwise as it was.
class ExpandedObject {
public:
  ExpandedObject(std::unique_ptr<llvm::WritableMemoryBuffer> Copy,
                 std::vector<CompressedSection> Lines)
      : Copy(std::move(Copy)), Lines(std::move(Lines)) {}

  llvm::StringRef bytes() const {
    return {Copy->getBufferStart(), Copy->getBufferSize()};
  }

  /// Expands .debug_line and .debug_aranges, which hold no meaningful bytes
  /// before: only a lookup of source lines and the declaring files of Go read
  /// them, and each does this first.  The file expanded must still be there.
  /// A section whose stream is broken reads as zeros, which describe nothing.
  /// Any thread may call it, at any time.
  void expandLines() const;

private:
  std::unique_ptr<llvm::WritableMemoryBuffer> Copy;
  std::vector<CompressedSection> Lines;
  mutable std::once_flag LinesExpanded;
};

/// The ELF file \p Bytes with every compressed section expanded.  Nothing
/// when no section is compressed, when \p Bytes are no ELF file, or when a
/// section cannot be expanded -- an unknown or unavailable compression, a
/// stream that does not hold the size its header states, or more than
/// limits::kMaxExpandedDebugSections in all.
std::unique_ptr<ExpandedObject> expandCompressedSections(llvm::StringRef Bytes);

} // namespace neverd

#endif // NEVERD_DEBUG_COMPRESSEDSECTIONS_H
