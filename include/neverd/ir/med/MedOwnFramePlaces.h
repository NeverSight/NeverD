//===- MedOwnFramePlaces.h - Frame words a function uses itself -*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// The places in its frame that a function uses for more than storing to them:
/// it loads from them, or it keeps their address, in memory or in a register
/// other than the stack pointer.  A caller only stores the words it passes a
/// call, and the callee may write them, so a word with such a place is none of
/// them.  Where nothing else says how many a callee takes, its arguments end
/// below the first such word.  Call-argument recovery and HighIR's call
/// arguments both ask here.
///
//===----------------------------------------------------------------------===//

#ifndef NEVERD_IR_MED_MEDOWNFRAMEPLACES_H
#define NEVERD_IR_MED_MEDOWNFRAMEPLACES_H

#include "neverd/ir/med/MedIR.h"

#include "llvm/ADT/STLFunctionalExtras.h"

#include <cstdint>
#include <optional>
#include <vector>

namespace neverd {

struct TargetRegInfo;

/// Three loads say nothing of a word: one by an instruction that changes it in
/// place (`or dword ptr [rsp+20h], 1`), one that pops it, which is how a caller
/// can free a word it passed, and one that stands for what a declared callee
/// reads (LowToMedSourceCalls.cpp).
class OwnFramePlaces {
public:
  /// \p PlaceOf tells how far an address lies from the stack pointer at the
  /// function's entry, where it knows.  All places count from there.
  OwnFramePlaces(
      const MedFunc &Func, const TargetRegInfo &TRI,
      llvm::function_ref<std::optional<int64_t>(const MedVar &)> PlaceOf);

  /// Whether one of them lies in the \p Bytes from \p Offset on.
  bool anyIn(int64_t Offset, int64_t Bytes) const;

  /// The first place at or above \p Offset whose address the function keeps:
  /// a callee may write what lies there, however far the object reaches.
  std::optional<int64_t> keptFrom(int64_t Offset) const;

private:
  std::vector<int64_t> Offsets; // in order
  std::vector<int64_t> Kept;    // in order, those whose address is kept
};

} // namespace neverd

#endif // NEVERD_IR_MED_MEDOWNFRAMEPLACES_H
