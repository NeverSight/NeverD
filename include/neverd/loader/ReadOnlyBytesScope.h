//===- ReadOnlyBytesScope.h - Immutable fixup indexes ---------*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// Reuse vector-fixup lookup storage during an immutable image analysis.
//===----------------------------------------------------------------------===//

#ifndef NEVERD_LOADER_READONLYBYTESSCOPE_H
#define NEVERD_LOADER_READONLYBYTESSCOPE_H

#include "neverd/Common.h"

#include <cstddef>
#include <memory>
#include <optional>
#include <vector>

namespace neverd {
struct BinaryImage;
namespace read_only_detail {
struct VectorFixupRecords;
struct VectorFixupIndex;
struct PE32CodeFixupIndex;
}

/// Share the fixup records of an unchanged linked image for one analysis.
/// The first range query builds the sorted records, once for every scope
/// that uses the index; being one copy, they are kept up to
/// limits::loader::kMaxSharedReadOnlyVectorFixups records rather than the
/// per-worker ceiling. The image and this index must outlive every scope
/// that uses it.
class ReadOnlyBytesIndex {
public:
  explicit ReadOnlyBytesIndex(const BinaryImage &Image);
  ~ReadOnlyBytesIndex();
  ReadOnlyBytesIndex(const ReadOnlyBytesIndex &) = delete;
  ReadOnlyBytesIndex &operator=(const ReadOnlyBytesIndex &) = delete;

private:
  friend class ReadOnlyBytesScope;
  std::unique_ptr<const read_only_detail::VectorFixupRecords> Records;
};

/// Optional PE32 storage-query acceleration on the calling thread. The image
/// and all its metadata must remain unchanged until this scope ends. Scopes
/// nest on the same thread; other images and oversized inventories use the
/// ordinary scans. Budgeted instruction indexes may share a complete sorted
/// inventory within this scope. Readers retain their validators and full
/// budget charges, including each instruction index's construction cost.
/// \p AnyFormat indexes the fixups of a linked image of any format: a reader
/// of immutable bytes then visits only those near the bytes it reads, which
/// are all the ordinary scan finds to conflict with them.
class ReadOnlyBytesScope {
public:
  explicit ReadOnlyBytesScope(const BinaryImage &Image, bool AnyFormat = false);
  explicit ReadOnlyBytesScope(const ReadOnlyBytesIndex &Prepared);
  ~ReadOnlyBytesScope();
  ReadOnlyBytesScope(const ReadOnlyBytesScope &) = delete;
  ReadOnlyBytesScope &operator=(const ReadOnlyBytesScope &) = delete;

private:
  const read_only_detail::VectorFixupIndex *Previous;
  std::unique_ptr<read_only_detail::VectorFixupIndex> Index;
};

/// Read a sequence of instructions from one unchanged PE32 image. The same
/// immutable storage checks apply to each instruction. The sorted relocation
/// inventory is built once and charged against the caller's work allowance.
class IndexedPE32CodeBytes {
public:
  IndexedPE32CodeBytes(const BinaryImage &Image, size_t &Work, size_t Limit);
  std::optional<std::vector<uint8_t>>
  read(va_t Address, uint32_t Size, const std::vector<va_t> &AbsoluteOperands,
       bool RequireRelocations = false);

private:
  bool charge(size_t Amount);
  const BinaryImage &Image;
  size_t &Work;
  size_t Limit;
  bool Valid = false;
  va_t MappedBegin = 0;
  va_t MappedEnd = 0;
  const uint8_t *MappedData = nullptr;
  size_t FixupCursor = 0;
  std::shared_ptr<const read_only_detail::PE32CodeFixupIndex> Index;
};
} // namespace neverd

#endif // NEVERD_LOADER_READONLYBYTESSCOPE_H
