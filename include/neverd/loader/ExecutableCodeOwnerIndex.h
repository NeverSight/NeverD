//===- ExecutableCodeOwnerIndex.h - Scoped code ownership -----*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//

#ifndef NEVERD_LOADER_EXECUTABLECODEOWNERINDEX_H
#define NEVERD_LOADER_EXECUTABLECODEOWNERINDEX_H

#include "neverd/Common.h"

#include <optional>
#include <tuple>
#include <utility>
#include <vector>

namespace neverd {

struct BinaryImage;

/// Index the slow metadata lookups for one unchanged image operation. The
/// caller must rebuild after changing imports, symbols, ranges, mappings or
/// architecture/mode. Const queries may be shared by all operation workers;
/// no cached state is attached to the publicly mutable BinaryImage.
class ExecutableCodeOwnerIndex {
public:
  // Builders that classify many direct calls also need the first raw
  // symbol at each address, including non-function aliases.
  enum class SymbolLookup { Linear, Indexed };
  explicit ExecutableCodeOwnerIndex(const BinaryImage &Image,
                                    SymbolLookup Lookup = SymbolLookup::Linear);

  /// Conservative work bound for one exact fragment query, or no bound when
  /// this index belongs to another image. Construction is operation-scoped;
  /// callers must still charge all unrelated live metadata queries.
  std::optional<size_t> fragmentLookupWork(const BinaryImage &Image) const;

private:
  friend struct BinaryImage;
  friend const Symbol *indexedSymbolAt(const BinaryImage &, va_t,
                                       const ExecutableCodeOwnerIndex *);
  friend bool
  isExplicitlyOwnedFunctionFragment(const BinaryImage &, va_t, va_t,
                                    const ExecutableCodeOwnerIndex *);
  friend bool hasExecutableCodeOwnerRange(const BinaryImage &, va_t, uint64_t,
                                          const ExecutableCodeOwnerIndex *);

  bool isImportStubAt(va_t Addr) const;
  bool hasFunctionSymbolAt(va_t Addr, bool IncludeBoundaryGuesses) const;
  bool hasKnownOrTypedOwnerAt(va_t Addr) const;
  bool startsKnownCodeRange(va_t Addr) const;
  va_t getFunctionMetadataEnd(va_t Entry) const;
  bool ownsFunctionFragment(va_t Entry, va_t Target) const;

  const BinaryImage *Image;
  std::vector<va_t> ImportStubs;
  std::vector<std::pair<va_t, va_t>> ImportRanges;
  std::vector<va_t> FunctionStarts;
  std::vector<va_t> NonGuessedFunctionStarts;
  // Two sorted runs sharing one allocation: KnownCodeRanges.size() unwind
  // ranges, then the normalized sized symbols. Ends are prefix maxima in
  // each run, just as in ImportRanges.
  std::vector<std::pair<va_t, va_t>> CodeRanges;
  // Where a known range begins that no range beginning earlier contains.
  std::vector<va_t> KnownRangeStarts;
  // Exact raw entries and their smallest finite end, without normalization
  // or merging overlapping functions into one owner.
  std::vector<std::pair<va_t, va_t>> FunctionMetadataEnds;
  // (raw primary entry, fragment begin, fragment end). Ranges merge only
  // within one exact primary owner; callable entries remain a separate fact.
  std::vector<std::tuple<va_t, va_t, va_t>> FunctionFragments;
  std::optional<std::vector<std::pair<va_t, size_t>>> SymbolOrder;
};

/// BinaryImage::hasExecutableCodeOwnerRange() with indexed single-owner
/// containment. For a one-byte lookup an index of this image also finds
/// enclosing unwind records hidden by a nested record.
bool hasExecutableCodeOwnerRange(const BinaryImage &Image, va_t Address,
                                 uint64_t Size,
                                 const ExecutableCodeOwnerIndex *Index);

/// Equivalent to BinaryImage::findSymbolAt, including its first non-section
/// alias in input order and unmodified address. Fall back to the live image
/// for an absent, foreign or ownership-only index.
const Symbol *indexedSymbolAt(const BinaryImage &Image, va_t Addr,
                              const ExecutableCodeOwnerIndex *Index);

/// Exact runtime metadata must link a non-primary range to an existing primary
/// function. Indexed and live queries share the same relationship rules; a
/// null or foreign index uses the live image.
bool isExplicitlyOwnedFunctionFragment(
    const BinaryImage &Image, va_t FunctionEntry, va_t Target,
    const ExecutableCodeOwnerIndex *Index = nullptr);

/// Work envelope for that exact query, including the live fallback for an
/// absent or foreign index. No value means the envelope overflows size_t.
std::optional<size_t> explicitFunctionFragmentLookupWork(
    const BinaryImage &Image, const ExecutableCodeOwnerIndex *Index = nullptr);

} // namespace neverd

#endif // NEVERD_LOADER_EXECUTABLECODEOWNERINDEX_H
