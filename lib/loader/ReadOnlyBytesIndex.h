//===- ReadOnlyBytesIndex.h - Budgeted storage queries --------*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// Bound immutable storage queries and scoped PE32 instruction indexes.
//===----------------------------------------------------------------------===//

#ifndef NEVERD_LIB_LOADER_READONLYBYTESINDEX_H
#define NEVERD_LIB_LOADER_READONLYBYTESINDEX_H

#include "neverd/Common.h"
#include "neverd/loader/ReadOnlyBytesScope.h"

#include <cstddef>
#include <memory>
#include <optional>
#include <vector>

namespace neverd {
struct BinaryImage;
struct RelocatedAddressField;

/// PE32-only budgeted forms of the shared immutable storage validators. Ordered
/// fixup inventories pay for logarithmic lookup and only the bounded overlap
/// window; vector inventories and nested mapping ownership still pay their full
/// scans.
std::optional<std::vector<uint8_t>>
readImmutableImageBytes(const BinaryImage &Image, va_t Address, uint32_t Size,
                        size_t &Work, size_t Limit);
std::optional<va_t>
readImmutablePE32CodePointerStorage(const BinaryImage &Image, va_t Address,
                                    size_t &Work, size_t Limit);

/// Validate one contiguous, immutable PE32 data table. Nonzero roles denote
/// exact, normalized HIGHLOW code-pointer fields. The consumer checks the
/// executable destinations independently when visiting them.
bool hasImmutablePE32TableWords(const BinaryImage &Image, va_t Address,
                                const std::vector<uint32_t> &Words,
                                const std::vector<uint8_t> &CodeFields,
                                size_t &Work, size_t Limit);

/// Stronger PE32 instruction storage: every supplied absolute operand must
/// have exactly one HIGHLOW relocation. Uses the ordinary code validator and
/// bounds fresh ordered lookups without constructing or caching an index.
/// The caller still owns instruction meaning and the target's runtime role.
std::optional<std::vector<uint8_t>> readRelocatedPE32CodeBytes(
    const BinaryImage &Image, va_t Address, uint32_t Size,
    const std::vector<va_t> &AbsoluteOperands, size_t &Work, size_t Limit);

/// Validate the same fields, charging only the overlapping vector records
/// when the calling thread has already indexed this image.
std::optional<std::vector<uint8_t>> readIndexedRelocatedPE32CodeBytes(
    const BinaryImage &Image, va_t Address, uint32_t Size,
    const std::vector<va_t> &AbsoluteOperands, size_t &Work, size_t Limit);

namespace read_only_detail {
struct PE32CodeFixup {
  enum class Kind { Forbidden, Base, Operand } Type;
  va_t Address;
  uint8_t Width;
  uint8_t BaseType = 0;
  const RelocatedAddressField *Field = nullptr;
};
struct PE32CodeFixupIndex {
  uint8_t MaximumWidth = 8;
  std::vector<PE32CodeFixup> Entries;
};
} // namespace read_only_detail

} // namespace neverd

#endif
