//===- LowStackOffsets.h - Stack pointer offsets in LowIR -----*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// Offsets from a function's entry stack pointer of the registers and
/// temporaries of its LowIR, solved over its blocks, and the writes that may
/// replace a slot of its frame.  CFG construction proves calls into a
/// function's own body, and what a RET pops, with them.
///
//===----------------------------------------------------------------------===//

#ifndef NEVERD_LIB_IR_LOW_LOWSTACKOFFSETS_H
#define NEVERD_LIB_IR_LOW_LOWSTACKOFFSETS_H

#include "../StackOffsetRange.h"

#include "neverd/ir/TargetRegInfo.h"
#include "neverd/ir/low/LowIR.h"

#include <compare>
#include <cstdint>
#include <map>
#include <optional>
#include <set>
#include <vector>

namespace neverd {

struct BinaryImage;

// Stack-pointer offsets for calls into a function's own body (see
// CFGBuilder::rewriteOwnInteriorCall).  A state maps the registers and
// temporaries known to lie within a range of offsets from a base to that base
// and range.  Base zero is the analysis' reference stack pointer; a stack
// pointer loaded from anywhere else starts a base of its own, named after the
// operation that loaded it, which only ever compares with itself.
struct StackOffsetKey {
  VnodeSpace Space;
  uint64_t Offset;
  uint16_t Size;
  auto operator<=>(const StackOffsetKey &) const = default;
};
using StackOffsetState = std::map<StackOffsetKey, StackOffsetRange>;
/// What the analysis needs of the target: its stack pointer, the width of a
/// pushed return address and of a full register, and the registers a call
/// keeps under the image's calling convention.
struct StackFrameModel {
  const TargetRegInfo *TRI = nullptr;
  BinaryFormat Format = BinaryFormat::Unknown;
  StackOffsetKey StackPointer{VnodeSpace::REG, 0, 0};
  uint16_t Width = 0;
  /// Every call leaves the stack pointer as it found it: the callee pops its
  /// own return address and nothing else, as under both x86-64 conventions.
  /// An i386 callee may pop its arguments too (`ret imm`).
  bool CallsKeepStackPointer = false;
  /// The image and the function whose calls the analysis follows, which
  /// decide each call's register contract (callRegisterContractOf).
  const BinaryImage *Img = nullptr;
  va_t Caller = InvalidVA;

  StackFrameModel(const BinaryImage &Image, va_t Function);
};
/// Follows offsets through constant adjustments and full-width copies; any
/// other write forgets what it overwrites.  A call keeps the stack pointer
/// (the callee pops its own return address) and the registers the calling
/// convention preserves.
void transferStackOffsets(const StackFrameModel &M, const LowOp &Op,
                          StackOffsetState &S);

/// Can the original i386 bodies be proved to access no stack arguments
/// beyond the first \p ArgumentBytes bytes on any direct call path?
bool usesOnlyStackArguments(const BinaryImage &Image,
                            const std::map<va_t, const LowFunc *> &Bodies,
                            va_t Target, int64_t ArgumentBytes);

/// A direct i386 call receives a pointer to a local as its first stack
/// argument. On entry there are \p ArgumentBytes bytes of pushed arguments
/// below that local, excluding the return address. Does the original entry
/// block initialize the whole word before any possible read of its bytes?
bool initializesFirstStackPointee(const BinaryImage &Image, const LowFunc &F,
                                  int64_t ArgumentBytes);

/// A matching SP at RET is insufficient if any reaching effect may replace
/// the physical PC. Only writes disjoint from this invocation's entire slot
/// preserve it. ABI register preservation does not bound a callee's stores.
/// \p Slot is the offset of the slot from the entry stack pointer: zero, the
/// default, is the return address's own.
bool mayWriteOwnReturnSlot(const StackFrameModel &M, const LowOp &Op,
                           const StackOffsetState &State, int64_t Slot = 0);

/// Forward fixpoint from the given block-entry states.  A join keeps the
/// values every incoming path knows, as the hull of their ranges.  A bound
/// still moving after limits::kStackOffsetWideningJoins joins at one block
/// becomes unbounded; otherwise states only lose entries or grow, so it ends.
void solveStackOffsets(const StackFrameModel &M, const LowFunc &Func,
                       std::vector<std::optional<StackOffsetState>> &In,
                       const std::set<va_t> &Returns = {});

} // namespace neverd

#endif // NEVERD_LIB_IR_LOW_LOWSTACKOFFSETS_H
