//===- AVRInstruction.h - AVR cores and instruction words -------*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// The AVR cores NeverD reads, the instructions each has, and an instruction
/// word decoded into its operands: the one authority the decoder, which
/// names an instruction, and the lifter, which gives it meaning, share.
///
/// The program counter counts 16-bit words; an image addresses its flash by
/// bytes, as an ELF file does, so a word address k is image address 2k.
///
//===----------------------------------------------------------------------===//

#ifndef NEVERD_LIFT_AVR_AVRINSTRUCTION_H
#define NEVERD_LIFT_AVR_AVRINSTRUCTION_H

#include "llvm/ADT/ArrayRef.h"

#include <cstddef>
#include <cstdint>
#include <optional>

namespace neverd::avr {

/// What a core has beyond the base set of the classic cores: SRAM with its
/// loads, stores and stack, ADIW and SBIW, and IJMP and ICALL.
enum Feature : uint16_t {
  Base = 0,
  Movw = 1 << 0,
  Lpmx = 1 << 1,
  Spm = 1 << 2,
  Spmx = 1 << 3,
  Break = 1 << 4,
  JmpCall = 1 << 5,
  Elpm = 1 << 6,
  Elpmx = 1 << 7,
  EijmpCall = 1 << 8,
  Mul = 1 << 9,
  Des = 1 << 10,
  Rmw = 1 << 11,
};

/// A core, as the architecture field of an ELF file's flags names it.
struct Profile {
  /// EF_AVR_ARCH: 2 for avr2, 25 for avr25, 5 for avr5, ...
  uint8_t Core = 0;
  uint16_t Features = 0;

  bool has(Feature F) const { return F == Base || (Features & F) == F; }
  /// The bytes a call pushes: the return address in words, three bytes on a
  /// core whose flash needs more than 16 bits of them.
  unsigned returnAddressBytes() const { return has(EijmpCall) ? 3 : 2; }
};

/// The profile of the core \p Core names, for the classic and enhanced cores
/// avr2 to avr6; none for avr1, which has no SRAM, the reduced core avrtiny
/// and the XMEGA cores, whose instructions and I/O NeverD does not model.
std::optional<Profile> profileOf(uint8_t Core);

/// The name of the core \p Core, as "avr5" or "xmega2".
const char *coreName(uint8_t Core);

enum class Id : uint8_t {
#define NEVERD_AVR_INSN(Id, Mnemonic, Mask, Match, Words, Form, Feature) Id,
#include "neverd/lift/AVR/AVRInstructions.def"
  Count,
};

/// How an instruction's operands lie in its words.
enum class Form : uint8_t {
  None,
  /// Rd and Rr, 0 to 31.
  RegReg,
  /// Rd, 16 to 31, and an 8-bit constant.
  HighImm,
  /// Rd, 0 to 31.
  Reg,
  /// Even Rd and Rr, the pairs MOVW copies.
  PairPair,
  /// Rd and Rr, 16 to 31.
  High4High4,
  /// Rd and Rr, 16 to 23.
  High3High3,
  /// The pair r25:r24, r27:r26, r29:r28 or r31:r30, and a 6-bit constant.
  PairImm,
  /// An I/O register 0 to 31 and a bit.
  IoBit,
  /// Rd and an I/O register 0 to 63.
  RegIo,
  /// An I/O register 0 to 63 and Rr.
  IoReg,
  /// A register and a bit.
  RegBit,
  /// A bit of SREG.
  Flag,
  /// A bit of SREG and a 7-bit word displacement.
  Branch,
  /// A 12-bit word displacement.
  Rel12,
  /// A 22-bit word address.
  Abs22,
  /// Rd and a 16-bit data address.
  RegAbs16,
  /// A 16-bit data address and Rr.
  Abs16Reg,
  /// Rd and a pointer register, plain or with increment or decrement.
  LoadPtr,
  /// A pointer register, plain or with increment or decrement, and Rr.
  StorePtr,
  /// Rd and Y or Z with a 6-bit displacement.
  LoadDisp,
  /// Y or Z with a 6-bit displacement, and Rr.
  StoreDisp,
  /// Z and a register.
  ZReg,
  /// A DES round, 0 to 15.
  Round,
};

/// An instruction word decoded.
struct Instruction {
  Id Op = Id::Nop;
  Form Layout = Form::None;
  /// 2 or 4.
  uint8_t Bytes = 2;
  /// The destination register and the source register, or the first of a
  /// pair; a store's stored register is \p R.
  uint8_t D = 0, R = 0;
  /// An immediate, a data or I/O address, a bit, a DES round, a
  /// displacement in bytes (Y+q, Z+q), or a word address.
  uint32_t K = 0;
  /// A branch's displacement in bytes, from the next instruction.
  int32_t Offset = 0;
};

/// The instruction whose words \p Bytes start, on the core \p Core; none for
/// a word no instruction of the core has, or a two-word one cut off.
std::optional<Instruction> decode(llvm::ArrayRef<uint8_t> Bytes,
                                  const Profile &Core);

/// The mnemonic of \p I as LLVM's disassembler writes it, which names the
/// aliases that the same words spell (`clr r1`, `brne`, `sei`).
const char *mnemonic(const Instruction &I);

/// The operands of \p I as LLVM's disassembler writes them, into \p Out of
/// \p Size bytes; a branch's target is relative to the instruction.
void operands(const Instruction &I, char *Out, size_t Size);

/// The image address \p I at \p Address goes to: a branch's or relative
/// jump's target, a JMP's or CALL's word address times two; none for any
/// other instruction.
std::optional<uint64_t> target(const Instruction &I, uint64_t Address);

} // namespace neverd::avr

#endif // NEVERD_LIFT_AVR_AVRINSTRUCTION_H
