//===- AVRLifter.h - AVR semantics -------------------------------*- C++
//-*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// The meaning of an AVR instruction in LowIR, and its control flow. The
/// decoder keeps the word after a skip instruction's own after its bytes, as
/// a skip passes over one instruction of one or two words.
///
//===----------------------------------------------------------------------===//

#ifndef NEVERD_LIFT_AVR_AVRLIFTER_H
#define NEVERD_LIFT_AVR_AVRLIFTER_H

#include "neverd/ir/low/LowIR.h"
#include "neverd/lift/AVR/AVRInstruction.h"
#include "neverd/lift/IntegerControl.h"

#include "llvm/ADT/ArrayRef.h"
#include "llvm/ADT/StringRef.h"

#include <capstone/capstone.h>
#include <vector>

namespace neverd::avr {

/// Whether \p I passes over the next instruction when its condition holds.
bool skips(const Instruction &I);

/// The bytes of the instruction after a skip, whose first word \p Next is:
/// two, or four for JMP, CALL, LDS and STS.
unsigned skippedBytes(uint16_t Next);

/// The control flow of \p Insn on \p Core.
IntegerControl control(const Profile &Core, const cs_insn &Insn);

/// Append the LowIR of \p Insn on \p Core to \p Ops; false, with nothing
/// appended, for an instruction NeverD does not lift.
bool lift(const Profile &Core, const cs_insn &Insn, std::vector<LowOp> &Ops);

/// Append to \p Ops the LowIR of the instructions at the start of \p Run,
/// which run one after the other from \p Address, where they are one 16-bit
/// operation, as code does a register pair's arithmetic, comparisons,
/// shifts, loads and stores and the stack pointer's writes a byte at a
/// time: the state as the last of them leaves it. Returns how many it
/// lifted; none, with nothing appended, where they are no such operation.
unsigned liftRun(const Profile &Core, va_t Address,
                 llvm::ArrayRef<Instruction> Run, std::vector<LowOp> &Ops);

/// RETI: the instruction word an interrupt handler returns with.
inline constexpr uint16_t ReturnFromInterruptWord = 0x9518;

/// Whether a function is an interrupt handler: one named \p Name as
/// avr-gcc names a vector's handler, or one that returns with RETI, as
/// \p ReturnWords gives the instruction word of each of its returns. A
/// handler starts with whatever r1 held where it interrupted, keeps every
/// register of the code it interrupts, takes nothing and returns nothing.
bool interruptHandler(llvm::StringRef Name,
                      llvm::ArrayRef<uint16_t> ReturnWords);

} // namespace neverd::avr

#endif // NEVERD_LIFT_AVR_AVRLIFTER_H
