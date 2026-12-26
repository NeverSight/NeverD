//===- X64HomeSlots.h - Reads of homed register arguments ------*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// Whether anything reads a register argument a Windows x64 prologue stores to
/// its home slot.
///
/// MSVC gives a local the home slot of an argument the body no longer needs,
/// and stores the register there first all the same:
///   mov [rsp+18h], r8; push rbx; sub rsp, 20h; and dword [rsp+40h], 0
///   ...; lea rcx, [rsp+40h]; call KeYieldProcessorEx
/// The callers of such a function leave R8 as it was.  A store of it reads an
/// argument only where some code reads a byte that still holds the register:
/// this body, or a routine it hands an address of the caller's argument area.
/// A structure passed by value starts the same way, and the routine then reads
/// all of it.  Where that code is out of sight, or too large to follow, the
/// calls of the function tell the two apart: no compiler passes a structure
/// in a register in which the caller's last call left what it pleased.
///
//===----------------------------------------------------------------------===//

#ifndef NEVERD_IR_LOW_X86_X64HOMESLOTS_H
#define NEVERD_IR_LOW_X86_X64HOMESLOTS_H

#include "neverd/Common.h"
#include "neverd/ir/low/CallRegisterBody.h"
#include "neverd/ir/low/CallRegisterEffects.h"

#include "llvm/ADT/STLFunctionalExtras.h"

#include <cstdint>
#include <functional>
#include <map>
#include <utility>
#include <vector>

namespace neverd {

struct BinaryImage;

/// A register argument the first block of a body stores to its home slot.
struct X64HomeSpill {
  /// The register's position among the integer arguments.
  size_t Position = 0;
  /// The store, among the first block's operations.
  size_t Op = 0;
  /// This body may read a byte that still holds the register, or lets out an
  /// address it does not know by which other code might.
  bool Read = false;
  /// Otherwise, the code it hands an address of the caller's argument area,
  /// each with the bytes that still hold the register then.
  std::vector<AddressedSlotRead> Readers;
  /// StackSlotArgumentRead::Local.
  bool Local = true;
};

/// The home spills of \p F.  None is reported for a body another entry or an
/// exception can enter, whose frame this does not follow.
std::vector<X64HomeSpill> x64HomeSpills(const BinaryImage &Img,
                                        CallRegisterBodyView F);

/// Whether \p F, whose first block stores the argument registers from
/// \p First on in their home slots, uses those slots and the words behind them
/// as no variadic body does.  va_arg writes none of them: a body that stores
/// anything else there has a local in the slot, and the address it hands on is
/// that local's, no va_list.  And va_arg steps its pointer over them, where a
/// body with a fixed number of arguments loads one the caller passed on the
/// stack from its own place.
bool x64HoldsOwnValues(const BinaryImage &Img, CallRegisterBodyView F,
                       size_t First);

/// What routines read through the address one of their register arguments
/// holds at entry, and what those they pass it on to read.
class X64ArgumentReads {
public:
  /// Calls the visitor with the body of the routine at the address, where the
  /// image has one.
  using BodyVisitor =
      std::function<void(va_t, llvm::function_ref<void(CallRegisterBodyView)>)>;

  X64ArgumentReads(const BinaryImage &Img, BodyVisitor VisitBody)
      : Img(Img), VisitBody(std::move(VisitBody)) {}

  enum class Use {
    /// None of them reads a byte of the slot.
    Unread,
    /// One of them reads such a byte, or may.
    Read,
    /// The address goes where this does not follow it, and what it did follow
    /// reads no such byte for certain.
    Unknown,
  };
  /// What they do with the bytes \p Slot names.  The answer depends on the
  /// image alone, not on what was asked before.
  Use use(const AddressedSlotRead &Slot);
  bool leavesUnread(const AddressedSlotRead &Slot) {
    return use(Slot) == Use::Unread;
  }

  /// Bytes some code reads, relative to the address.
  struct Range {
    int64_t Begin = 0, End = 0;
    /// The address is one known offset, not a range a loop steps over.
    bool Exact = false;
    bool operator==(const Range &) const = default;
  };

private:
  /// What one body reads itself.
  struct Reads {
    /// The body keeps the address to itself but for \c Forwards.
    bool Bounded = false;
    /// The operations the answer took, which every question that uses it is
    /// charged.
    size_t Work = 0;
    std::vector<Range> Bytes;
    struct Forward {
      va_t Callee = InvalidVA;
      unsigned Position = 0;
      int64_t Distance = 0;
    };
    std::vector<Forward> Forwards;
  };

  const Reads &readsOf(va_t Entry, unsigned Position);
  Reads scan(CallRegisterBodyView F, unsigned Position) const;

  const BinaryImage &Img;
  BodyVisitor VisitBody;
  std::map<std::pair<va_t, unsigned>, Reads> Known;
};

/// The summaries of \p Effects in which a home spill has fewer readers left
/// (StackSlotArgumentRead::Readers) once \p Reads has told which of them read
/// what the slot holds of the register, or holds no argument by the calls of
/// \p Effects (StackSlotArgumentRead::Unset).
std::map<va_t, LocalRegisterEffect>
settleX64HomeSpills(const LocalRegisterEffectRefs &Effects,
                    X64ArgumentReads &Reads);

} // namespace neverd

#endif // NEVERD_IR_LOW_X86_X64HOMESLOTS_H
