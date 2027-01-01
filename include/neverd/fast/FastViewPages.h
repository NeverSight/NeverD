//===- FastViewPages.h - Navigation for a full FAST view --------*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// A full set of FAST pages with compact instruction positions for viewers.
///
//===----------------------------------------------------------------------===//

#ifndef NEVERD_FAST_FASTVIEWPAGES_H
#define NEVERD_FAST_FASTVIEWPAGES_H

#include "neverd/Common.h"
#include "neverd/fast/FastDecompile.h"

#include "llvm/ADT/ArrayRef.h"
#include "llvm/Support/Error.h"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <string>
#include <utility>
#include <vector>

namespace neverd::fast {

struct FastBytecodeOptions;
class StatedFunctions;

/// A short map replaces both full-width navigation lists when the address
/// span and line numbers fit. Read either form through the visitors below.
struct FastViewPages {
  struct ShortMap {
    va_t Base = 0;
    /// The first Anchors pairs are statement starts in line order.
    /// The rest are instruction positions in address order.
    size_t Anchors = 0;
    std::vector<std::pair<uint16_t, uint16_t>> Positions;
  };
  FastDecompileOutput Output;
  std::vector<ShortMap> Maps;

  llvm::Error read(const BinaryImage &Image,
                   llvm::ArrayRef<std::pair<va_t, std::string>> Functions,
                   const FastBytecodeOptions *Options = nullptr,
                   const StatedFunctions *Stated = nullptr);

  /// Visit the first statement on each line in [Begin, End).
  template <typename Fn>
  void forEachLine(size_t Page, size_t Begin, size_t End, Fn Visit) const {
    if (!Maps.empty() && !Maps[Page].Positions.empty()) {
      const ShortMap &Map = Maps[Page];
      const auto Last = Map.Positions.begin() + Map.Anchors;
      auto I =
          std::lower_bound(Map.Positions.begin(), Last, Begin,
                           [](auto P, size_t Line) { return P.second < Line; });
      for (; I != Last && I->second < End; ++I)
        Visit(static_cast<uint32_t>(I->second), Map.Base + I->first);
      return;
    }
    const auto &Lines = Output.Functions[Page].Lines;
    auto I =
        std::lower_bound(Lines.begin(), Lines.end(), Begin,
                         [](auto P, size_t Line) { return P.first < Line; });
    for (; I != Lines.end() && I->first < End; ++I)
      Visit(I->first, I->second);
  }

  /// Visit in instruction order, including discontiguous ranges and lines
  /// shared by several instructions. Independent pages use full addresses.
  template <typename Fn> void forEachInstruction(size_t Page, Fn Visit) const {
    forEachInstruction(Page, 0, SIZE_MAX, Visit);
  }

  /// Restrict traversal to instruction indices [First, End). Statement
  /// anchors at the head of a short map do not count as instructions.
  template <typename Fn>
  void forEachInstruction(size_t Page, size_t First, size_t End,
                          Fn &&Visit) const {
    if (!Maps.empty() && !Maps[Page].Positions.empty()) {
      const ShortMap &Map = Maps[Page];
      for (const auto &[Offset, Line] : llvm::ArrayRef(Map.Positions)
                                            .drop_front(Map.Anchors)
                                            .take_front(End)
                                            .drop_front(First))
        Visit(Map.Base + Offset, static_cast<uint32_t>(Line));
      return;
    }
    for (const auto &[Address, Line] :
         llvm::ArrayRef(Output.Functions[Page].Instructions)
             .take_front(End)
             .drop_front(First))
      Visit(Address, Line);
  }
};

} // namespace neverd::fast

#endif // NEVERD_FAST_FASTVIEWPAGES_H
