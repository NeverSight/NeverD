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

#include <memory>

namespace neverd {
struct BinaryImage;
namespace read_only_detail {
struct VectorFixupRecords;
struct VectorFixupIndex;
}

/// Share the fixup records of an unchanged linked image for one analysis.
/// The first range query builds the sorted records. The image and this
/// index must outlive every scope that uses it.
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
} // namespace neverd

#endif // NEVERD_LOADER_READONLYBYTESSCOPE_H
