//===- BodyBlockIndex.h - Block positions and entry addresses ---*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// Look up successors, predecessors and branch targets in one call summary.
///
//===----------------------------------------------------------------------===//

#ifndef NEVERD_LIB_IR_LOW_BODYBLOCKINDEX_H
#define NEVERD_LIB_IR_LOW_BODYBLOCKINDEX_H

#include "neverd/ir/low/LowIR.h"

#include "llvm/ADT/ArrayRef.h"
#include "llvm/ADT/STLExtras.h"
#include "llvm/ADT/SmallVector.h"

#include <cstddef>
#include <map>
#include <optional>

namespace neverd {

// CFGBuilder normally numbers blocks in storage order. In that case an
// edge needs only a bounds check. Keep the last position for each ID in
// other bodies, including a malformed body with duplicate IDs.
class BodyBlockIndex {
  std::map<int, size_t> Positions;
  llvm::SmallVector<va_t, 16> Starts;

public:
  explicit BodyBlockIndex(llvm::ArrayRef<LowBlock> Blocks) {
    Starts.reserve(Blocks.size());
    bool Sequential = true;
    for (const auto &B : Blocks) {
      Sequential &= static_cast<size_t>(B.Id) == Starts.size();
      Starts.push_back(B.StartAddr);
    }
    if (!Sequential)
      for (size_t I = 0; I < Blocks.size(); ++I)
        Positions.insert_or_assign(Blocks[I].Id, I);
    if (!llvm::is_sorted(Starts))
      llvm::sort(Starts);
  }

  bool uniqueIDs() const {
    return Positions.empty() || Positions.size() == Starts.size();
  }

  std::optional<size_t> indexOf(int Id) const {
    if (Positions.empty()) {
      if (static_cast<size_t>(Id) < Starts.size())
        return static_cast<size_t>(Id);
    } else if (auto It = Positions.find(Id); It != Positions.end())
      return It->second;
    return std::nullopt;
  }

  bool startsAt(va_t Address) const {
    return llvm::binary_search(Starts, Address);
  }
};

} // namespace neverd

#endif // NEVERD_LIB_IR_LOW_BODYBLOCKINDEX_H
