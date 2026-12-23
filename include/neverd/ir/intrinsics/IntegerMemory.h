//===- IntegerMemory.h - RISC-V and PowerPC memory instruction forms --===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// Selectors retain the architectural operation, width and ordering through
/// every IR. Native code generation and single-hart evaluation consume the same
/// description.
///
//===----------------------------------------------------------------------===//

#ifndef NEVERD_IR_INTRINSICS_INTEGERMEMORY_H
#define NEVERD_IR_INTRINSICS_INTEGERMEMORY_H

#include "neverd/Common.h"
#include "neverd/ir/intrinsics/Intrinsics.h"

#include <iterator>
#include <optional>

namespace neverd::integer_memory {
enum class Operation {
  Fence,
  Reserve,
  Conditional,
  Add,
  Swap,
  Xor,
  Or,
  And,
  SMin,
  SMax,
  UMin,
  UMax,
  /// A register of the processor's own, by the number the selector gives:
  /// read into a result, written from the one input, or both at once.
  RegisterRead,
  RegisterWrite,
  RegisterExchange
};
struct Form {
  Operation Op;
  const char *Name;
  unsigned Bytes;
  unsigned Ordering = 0;
  /// The selector is the instruction's own number operand, spelled after
  /// its registers: a register's number, or a level.
  bool SpellsSelector = false;
  unsigned inputs() const {
    switch (Op) {
    case Operation::Fence:
    case Operation::RegisterRead:
      return 0;
    case Operation::Reserve:
    case Operation::RegisterWrite:
    case Operation::RegisterExchange:
      return 1;
    default:
      return 2;
    }
  }
  bool hasResult() const {
    return Op != Operation::Fence && Op != Operation::RegisterWrite;
  }
  bool matchesSignature(unsigned NumInputs, unsigned OutputBytes,
                        unsigned RegisterBytes) const {
    return NumInputs == 2 + inputs() &&
           OutputBytes == (hasResult() ? RegisterBytes : 0);
  }
};
/// The Xtensa instructions Intrinsic::XtensaBarrier stands for, by its
/// selector: MEMW and EXTW order memory and external effects, the others
/// synchronize the processor's pipeline.
inline constexpr const char *XtensaBarrierNames[] = {
    "memw", "extw", "isync", "rsync", "esync", "dsync", "excw"};

/// The AVR instructions Intrinsic::AVRControl stands for, by its selector:
/// SLEEP waits in the sleep mode the program set, WDR restarts the watchdog
/// timer and BREAK stops for an on-chip debugger.
inline constexpr const char *AVRControlNames[] = {"sleep", "wdr", "break"};
constexpr bool owns(Intrinsic Id) {
  switch (Id) {
#define NEVERD_INTEGER_MEMORY_INTRINSIC(Name, Value, CName)                    \
  case Intrinsic::Name:
#include "neverd/ir/intrinsics/IntegerMemory.def"
    return true;
  default:
    return false;
  }
}
inline std::optional<Form> form(Arch A, Intrinsic Id, uint64_t Key) {
  using O = Operation;
  if (Id == Intrinsic::RISCVFence && isRISCV(A) && Key <= 255)
    return Form{O::Fence, "fence", 0};
  if (Id == Intrinsic::SPARCBarrier && isSPARC(A) && Key <= 0x7f)
    return Form{O::Fence, "membar", 0};
  if (Id == Intrinsic::XtensaBarrier && isXtensa(A) &&
      Key < std::size(XtensaBarrierNames))
    return Form{O::Fence, XtensaBarrierNames[Key], 0};
  if (Id == Intrinsic::AVRControl && isAVR(A) &&
      Key < std::size(AVRControlNames))
    return Form{O::Fence, AVRControlNames[Key], 0};
  if (isXtensa(A) && Key <= 255) {
    switch (Id) {
    case Intrinsic::XtensaReadSpecial:
      return Form{O::RegisterRead, "rsr", 4, 0, true};
    case Intrinsic::XtensaWriteSpecial:
      return Form{O::RegisterWrite, "wsr", 4, 0, true};
    case Intrinsic::XtensaExchangeSpecial:
      return Form{O::RegisterExchange, "xsr", 4, 0, true};
    case Intrinsic::XtensaReadUser:
      return Form{O::RegisterRead, "rur", 4, 0, true};
    case Intrinsic::XtensaWriteUser:
      return Form{O::RegisterWrite, "wur", 4, 0, true};
    case Intrinsic::XtensaRaiseLevel:
      if (Key <= 15)
        return Form{O::RegisterRead, "rsil", 4, 0, true};
      return std::nullopt;
    case Intrinsic::XtensaWaitInterrupt:
      if (Key <= 15)
        return Form{O::Fence, "waiti", 0, 0, true};
      return std::nullopt;
    default:
      break;
    }
  }
  if (Id == Intrinsic::PPCBarrier && isPowerPC(A)) {
    switch (Key) {
#define NEVERD_PPC_BARRIER(Word, Selector, Mnemonic)                           \
  case Selector:                                                               \
    return Form{O::Fence, Mnemonic, 0};
#include "neverd/ir/intrinsics/IntegerMemory.def"
    default:
      return std::nullopt;
    }
  }
  if (Id == Intrinsic::PPCReservation && isPowerPC(A)) {
    switch (Key) {
#define NEVERD_PPC_RESERVATION(XO, Selector, Op, Bytes, Mnemonic)              \
  case Selector:                                                               \
    if (Bytes == 8 && !isPowerPC64(A))                                         \
      return std::nullopt;                                                     \
    return Form{O::Op, Mnemonic, Bytes};
#include "neverd/ir/intrinsics/IntegerMemory.def"
    default:
      return std::nullopt;
    }
  }
  if (Id != Intrinsic::RISCVAtomic || !isRISCV(A) || Key > 255 ||
      ((Key & 1) && isRISCV32(A)))
    return std::nullopt;
  const unsigned Bytes = Key & 1 ? 8 : 4, Order = Key >> 1 & 3;
  switch (Key >> 3) {
#define NEVERD_RISCV_ATOMIC(Funct5, Op, Mnemonic)                              \
  case Funct5:                                                                 \
    return Form{O::Op, Mnemonic, Bytes, Order};
#include "neverd/ir/intrinsics/IntegerMemory.def"
  default:
    return std::nullopt;
  }
}
} // namespace neverd::integer_memory
#endif // NEVERD_IR_INTRINSICS_INTEGERMEMORY_H
