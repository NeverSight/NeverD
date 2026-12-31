//===- CallArgumentSetup.h - What code sets for a call it makes -*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// What the code on the ways to a call leaves in its argument registers.  A
/// call whose callee nothing describes passes what its caller set for it.
///
//===----------------------------------------------------------------------===//

#ifndef NEVERD_IR_LOW_CALLARGUMENTSETUP_H
#define NEVERD_IR_LOW_CALLARGUMENTSETUP_H

#include "neverd/Common.h"
#include "neverd/ir/TargetRegInfo.h"
#include "neverd/ir/low/LowIR.h"

#include "llvm/ADT/ArrayRef.h"

#include <array>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <map>

namespace neverd {

/// The argument registers of one call.
struct CallArgumentSetup {
  /// The registers of each bank the setup covers.
  static constexpr size_t kRegisters = 8;
  /// Bit K: on every way to the call the Kth integer register holds a value
  /// the function set or was entered with, not what an earlier call left.
  uint8_t Held = 0;
  /// How many low bytes of each of those the function computes: 4 where every
  /// way sets a zero-extended 32-bit value.
  std::array<uint8_t, kRegisters> HeldBytes{};
  /// Bit K: every way sets the Kth integer register after any earlier call and
  /// reads it nowhere before this one.  A way may also leave there what the
  /// function was entered with, where another sets it: `if (tagged) p &= ~3;
  /// hook(p)` clears the bits where p arrived.  Arithmetic on the register
  /// goes on with what it held, so a pointer a loop reads through and advances
  /// was not set for the call.
  uint8_t SetForCall = 0;
  /// The subset of SetForCall computed in place on at least one path,
  /// such as an accumulated length that the loop itself never tests.
  uint8_t UpdatedForCall = 0;
  /// Bit K: every way leaves in the Kth integer register what the function was
  /// entered with, or what arithmetic made of that.
  uint8_t Entered = 0;
  /// How many low bytes of each vector register every way sets for the call,
  /// 0 for none.  Storing a whole vector is a copy of memory that passes
  /// nothing, but a scalar may be passed and kept as well.  A floating result
  /// the function reads counts as set where a call returned it.
  std::array<uint8_t, kRegisters> Vectors{};
  /// Bit K: nothing before this call reads the Kth of those.
  uint8_t VectorsForCall = 0;
  /// Every way sets the first vector register or leaves in it what the call
  /// before this one did, which may return a floating result there.
  bool FirstVectorMayBeResult = false;
};

/// The setups of the calls of one function.
class CallArgumentSetups {
public:
  /// \p Blocks starts with the entry block.  The first
  /// CallArgumentSetup::kRegisters argument registers count that \p Registers
  /// gives each bank in an image of \p Format.  \p ReturnsNoFloat knows the
  /// calls whose callee leaves the floating return register alone.
  CallArgumentSetups(llvm::ArrayRef<LowBlock> Blocks,
                     const TargetRegInfo &Registers, BinaryFormat Format,
                     std::function<bool(const LowOp &)> ReturnsNoFloat = {});

  /// That of the call at op \p Call of \p Block, one of the blocks.
  CallArgumentSetup at(const LowBlock &Block, size_t Call);

  /// Only writes reaching the call from within its block. Leave incoming
  /// registers unresolved without following edges or indexing other blocks.
  CallArgumentSetup inBlock(const LowBlock &Block, size_t Call);

private:
  CallArgumentSetup collect(const LowBlock &Block, size_t Call,
                            bool FollowPredecessors);

  /// How many low bytes the op at \p Index of \p Block merges into a register,
  /// 0 where it is no masked merge (findMaskedMerges).
  uint8_t mergedBytes(const LowBlock &Block, size_t Index);

  llvm::ArrayRef<LowBlock> Blocks;
  const TargetRegInfo &Registers;
  llvm::ArrayRef<uint64_t> Integers, Vectors;
  std::function<bool(const LowOp &)> ReturnsNoFloat;
  /// The blocks by their numbers, filled once a way leaves a call's own.
  std::map<int, size_t> IndexOf;
  /// The bytes each block's masked merges write, by op, once asked for.
  std::map<const LowBlock *, std::map<size_t, uint8_t>> Merges;
};

} // namespace neverd

#endif // NEVERD_IR_LOW_CALLARGUMENTSETUP_H
