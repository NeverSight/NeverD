//===- X64AddressWalk.h - Following an address over a body -----*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// One walk over the body of a Windows x64 function that follows an address
/// from the entry on: its stack pointer, or what an argument register holds.
/// The questions of who reads the arguments a caller leaves on the stack, or
/// a prologue stores there, are its clients.
///
//===----------------------------------------------------------------------===//

#ifndef NEVERD_LIB_IR_LOW_X86_X64ADDRESSWALK_H
#define NEVERD_LIB_IR_LOW_X86_X64ADDRESSWALK_H

#include "../StackAddressFlow.h"

#include "neverd/ir/TargetRegInfo.h"
#include "neverd/ir/low/CallRegisterBody.h"

#include "llvm/ADT/STLFunctionalExtras.h"

#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <set>

namespace neverd {

struct BinaryImage;

namespace x64_walk {

inline constexpr int64_t kPointerBytes = 8;
inline constexpr size_t kHomeSlots = 4;

/// Where the home slot of the integer argument at \p Position lies above the
/// stack pointer at the entry.
inline constexpr int64_t homeSlot(size_t Position) {
  return kPointerBytes * (int64_t(Position) + 1);
}

/// A floating-point intrinsic's bounded access in the ordinary address
/// space. The address is an input index in the LowIR operation.
struct FloatingAccess {
  unsigned Address;
  unsigned Bytes;
  bool Writes;
};
std::optional<FloatingAccess> floatingAccess(const LowOp &Op);

/// What a walk knows at one point of a body.
struct WalkState {
  /// The addresses values may hold.
  StackState Values;
  /// Those they hold on every way here, each at one offset.
  StackState Sure;
  /// Where the followed address is another object's: what each of the body's
  /// own home slots may hold of it.
  std::array<StackValue, kHomeSlots> Saved{};
  /// The bytes of each home slot that may still hold the register the first
  /// block stored there.
  std::array<uint8_t, kHomeSlots> Held{};
};

/// Whether a walk from the entry of \p F meets every way through it.
bool walkable(CallRegisterBodyView F);

/// Run \p Step over the operations of \p F, from \p Entry on, until what each
/// block is entered with settles, and count them in \p Work.  False where
/// \p Step gives up, a block stays unreached or the work limit ends it.
bool walk(CallRegisterBodyView F, WalkState Entry, size_t &Work,
          llvm::function_ref<bool(const LowBlock &, size_t, WalkState &)> Step);

/// Whether the value the load at \p Load of \p Block takes is read only where
/// a constant absorbs it (`and dword [m], 0` stores 0 whatever lay there).
bool loadAbsorbed(const LowBlock &Block, size_t Load);

/// The integer arguments of the Windows x64 convention, where \p Img has it.
std::optional<IntegerArgumentLayout> homeSlotLayout(const BinaryImage &Img);

/// What a body is entered with where the walk follows its frame: nothing but
/// its stack pointer is an address of it.
WalkState bodyEntry();

/// What it is entered with where the walk follows the object whose address the
/// argument register \p Register holds.  \p ThroughHomes says to follow that
/// address through the body's own home slots too, where MSVC keeps an argument
/// it needs again.
WalkState argumentEntry(uint64_t Register, bool ThroughHomes);

/// What the walks of both sides do with an operation: a client says what a
/// read of memory, an address that leaves the followed values, a store and a
/// call mean to it.  Each hook returns false to give the walk up.
class AddressWalk {
public:
  /// \p Kept is the register that always holds an address of the followed
  /// object: the stack pointer, where that is the body's own frame.
  /// \p StackProbes is \p Img's index, where the caller has one.
  AddressWalk(const BinaryImage &Img, CallRegisterBodyView F,
              const IntegerArgumentLayout &Layout, std::optional<StackKey> Kept,
              const libc::StackProbeIndex *StackProbes)
      : Layout(Layout), Flow(Img, F, Kept, StackProbes),
        OwnFrame(Kept.has_value()) {
    for (const LowBlock &Block : F.Blocks)
      Starts.insert(Block.StartAddr);
  }
  virtual ~AddressWalk() = default;

  /// Follow the operation at \p I of \p Block.
  bool step(const LowBlock &Block, size_t I, WalkState &S);

protected:
  virtual bool read(const LowBlock &Block, size_t I, const StackValue &Address,
                    unsigned Bytes, WalkState &S) = 0;
  /// An address goes where the walk does not follow it.
  virtual bool escape(const StackValue &Address, WalkState &S) = 0;
  /// The body returns with \p Address in the result register.
  virtual bool returned(const StackValue &Address, WalkState &S) {
    return escape(Address, S);
  }
  virtual bool store(const LowBlock &Block, const LowOp &Op, WalkState &S) = 0;
  /// \p Address is the argument at \p Position of a call of \p Callee, or of
  /// code no one names (InvalidVA).
  virtual bool pass(va_t Callee, unsigned Position, const StackValue &Address,
                    WalkState &S) = 0;

  /// Whether \p Op changes what the argument register \p Register holds: a
  /// call may change any of them, but for one of the stack probe.
  bool changes(const LowOp &Op, uint64_t Register) const;

  const IntegerArgumentLayout &Layout;

private:
  bool transfer(const LowBlock &Block, const LowOp &Op, WalkState &S);
  std::optional<size_t> ownHomeSlot(const NdVar &Address,
                                    const WalkState &S) const;
  bool save(const LowOp &Store, WalkState &S) const;

  StackAddressFlow Flow;
  /// The walk follows an address of the body's own frame.
  bool OwnFrame;
  std::set<va_t> Starts;
};

} // namespace x64_walk
} // namespace neverd

#endif // NEVERD_LIB_IR_LOW_X86_X64ADDRESSWALK_H
