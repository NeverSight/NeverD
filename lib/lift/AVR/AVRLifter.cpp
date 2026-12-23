//===- AVRLifter.cpp - AVR semantics --------------------------------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// Lift the AVR's instructions from their words, decoded by the table the
/// decoder shares, with the flags each sets as Microchip's AVR Instruction
/// Set Manual gives them. A comparison and a subtraction set C, Z, V and S as
/// the unsigned and signed comparisons of their operands, which they equal.
/// A data address is the image address 0x800000 past it; a load from the
/// first 32 data addresses, where the registers lie, and the XMEGA and
/// reduced cores' instructions refuse their function, as do SPM, DES and the
/// undefined pointer forms that both use and step the register they load.
/// SLEEP, WDR and BREAK are native operations, which C writes as inline
/// assembly.
///
//===----------------------------------------------------------------------===//

#include "neverd/lift/AVR/AVRLifter.h"

#include "neverd/lift/AVR/AVRRegisters.h"
#include "neverd/lift/LiftCommon.h"

#include "llvm/ADT/STLExtras.h"
#include "llvm/Support/Endian.h"

#include <optional>

namespace neverd::avr {
namespace {

struct State : LiftStateBase {
  using LiftStateBase::LiftStateBase;

  /// Register r(I) read: a byte of its pair, so that the bytes a function
  /// starts with are the pairs' values.
  NdVar r(unsigned I) {
    NdVar Out = makeTemp(1);
    emit(NdOp::SUBBYTES, Out, {pair(I / 2), NdVar::scalar(I & 1, 4)});
    return Out;
  }
  /// Register r(I) written, which keeps the other byte of its pair.
  static NdVar out(unsigned I) { return NdVar::reg(reg::r(I), 1); }
  static NdVar pair(unsigned K) { return NdVar::reg(reg::pair(K), 2); }
  static NdVar flag(unsigned Bit) { return NdVar::reg(reg::flag(Bit), 1); }
  static NdVar sp() { return NdVar::reg(reg::SP, 4); }
  static NdVar k(uint64_t Value, uint16_t Bytes = 1) {
    return NdVar::scalar(Value, Bytes);
  }

  NdVar op(NdOp Opcode, const NdVar &A, uint16_t Bytes = 0) {
    NdVar Out = makeTemp(Bytes ? Bytes : A.Size);
    emit(Opcode, Out, {A});
    return Out;
  }
  NdVar op(NdOp Opcode, const NdVar &A, const NdVar &B, uint16_t Bytes = 0) {
    NdVar Out = makeTemp(Bytes ? Bytes : A.Size);
    emit(Opcode, Out, {A, B});
    return Out;
  }
  NdVar cmp(NdOp Opcode, const NdVar &A, const NdVar &B) {
    return op(Opcode, A, B, 1);
  }
  NdVar widen(const NdVar &V, uint16_t Bytes, bool Signed = false) {
    if (V.Size == Bytes)
      return V;
    return op(Signed ? NdOp::INT_SEXT : NdOp::INT_ZEXT, V, Bytes);
  }
  NdVar byteOf(const NdVar &V, unsigned Index) {
    NdVar Out = makeTemp(1);
    emit(NdOp::SUBBYTES, Out, {V, NdVar::scalar(Index, 4)});
    return Out;
  }
  /// Bit \p B of the byte \p V, as 0 or 1.
  NdVar bit(const NdVar &V, unsigned B) {
    return op(NdOp::INT_AND, B ? op(NdOp::INT_RIGHT, V, k(B, V.Size)) : V,
              k(1, V.Size));
  }
  NdVar boolOf(const NdVar &V) {
    return cmp(NdOp::INT_NOTEQUAL, V, k(0, V.Size));
  }
  void set(const NdVar &To, const NdVar &V) { emit(NdOp::COPY, To, {V}); }
  void setFlag(unsigned Bit, const NdVar &V) { set(flag(Bit), V); }
  /// N, Z and S = N ^ V of the result \p R, V already set.
  void signAndZero(const NdVar &R) {
    const NdVar N = cmp(NdOp::INT_SLESS, R, k(0, R.Size));
    setFlag(reg::N, N);
    setFlag(reg::Z_, cmp(NdOp::INT_EQUAL, R, k(0, R.Size)));
    setFlag(reg::S, cmp(NdOp::BOOL_XOR, N, flag(reg::V)));
  }

  /// The image address of the data address \p Address.
  NdVar dataAddress(const NdVar &Address) {
    return op(NdOp::INT_ADD, widen(Address, 4),
              NdVar::addressFragment(reg::DataSpace, 4));
  }
  NdVar load(const NdVar &Address, uint16_t Bytes = 1) {
    NdVar Out = makeTemp(Bytes);
    emit(NdOp::LOAD, Out, {Address});
    return Out;
  }
  void store(const NdVar &Address, const NdVar &Value) {
    emit(NdOp::STORE, {}, {Address, Value});
  }
};

uint16_t firstWord(const cs_insn &I) {
  return llvm::support::endian::read16le(I.bytes);
}

/// The image address of the stack pointer's own data address: the stack
/// pointer register names the last byte pushed, one above the free byte the
/// processor's points to, as other machines' stack pointers do.
NdVar stackDataAddress(State &S) {
  return S.op(NdOp::INT_SUB, State::sp(), S.k(1, 4));
}

/// SREG as one byte, from its bits.
NdVar sreg(State &S) {
  NdVar Value = S.flag(reg::C);
  for (unsigned Bit = 1; Bit < 8; ++Bit)
    Value =
        S.op(NdOp::INT_OR, Value, S.op(NdOp::INT_LEFT, S.flag(Bit), S.k(Bit)));
  return Value;
}

void setSREG(State &S, const NdVar &Value) {
  for (unsigned Bit = 0; Bit < 8; ++Bit)
    S.setFlag(Bit, S.bit(Value, Bit));
}

/// The register an I/O or data address names, where one does: SREG, the
/// stack pointer's bytes, RAMPZ and EIND. Read as a byte, written as one.
enum class CoreRegister { None, SREG, SPL, SPH, RAMPZ, EIND };

CoreRegister ioRegister(unsigned Io) {
  switch (Io) {
  case reg::IoSREG:
    return CoreRegister::SREG;
  case reg::IoSPL:
    return CoreRegister::SPL;
  case reg::IoSPH:
    return CoreRegister::SPH;
  case reg::IoRAMPZ:
    return CoreRegister::RAMPZ;
  case reg::IoEIND:
    return CoreRegister::EIND;
  default:
    return CoreRegister::None;
  }
}

NdVar readCore(State &S, CoreRegister R) {
  switch (R) {
  case CoreRegister::SREG:
    return sreg(S);
  case CoreRegister::SPL:
    return S.byteOf(stackDataAddress(S), 0);
  case CoreRegister::SPH:
    return S.byteOf(stackDataAddress(S), 1);
  case CoreRegister::RAMPZ:
    return NdVar::reg(reg::RAMPZ, 1);
  case CoreRegister::EIND:
    return NdVar::reg(reg::EIND, 1);
  case CoreRegister::None:
    break;
  }
  return S.k(0);
}

void writeCore(State &S, CoreRegister R, const NdVar &Value) {
  switch (R) {
  case CoreRegister::SREG:
    setSREG(S, Value);
    return;
  case CoreRegister::SPL:
  case CoreRegister::SPH: {
    // A byte of the 16-bit data address; the image address keeps the data
    // space's place.
    const unsigned Shift = R == CoreRegister::SPL ? 0 : 8;
    const NdVar Kept = S.op(NdOp::INT_AND, stackDataAddress(S),
                            S.k(~(uint64_t(0xFF) << Shift) & 0xFFFFFFFF, 4));
    const NdVar Placed = S.op(NdOp::INT_LEFT, S.widen(Value, 4), S.k(Shift, 4));
    S.set(S.sp(),
          S.op(NdOp::INT_ADD, S.op(NdOp::INT_OR, Kept, Placed), S.k(1, 4)));
    return;
  }
  case CoreRegister::RAMPZ:
    S.set(NdVar::reg(reg::RAMPZ, 1), Value);
    return;
  case CoreRegister::EIND:
    S.set(NdVar::reg(reg::EIND, 1), Value);
    return;
  case CoreRegister::None:
    return;
  }
}

/// A load or store of the data address \p Address, a constant: the core
/// registers it names, memory past the registers; none for the registers
/// themselves, which a load or store of theirs reaches by their data
/// addresses.
std::optional<CoreRegister> dataRegister(uint32_t Address) {
  if (Address < reg::IoBase)
    return std::nullopt;
  if (Address < reg::IoBase + 64)
    return ioRegister(Address - reg::IoBase);
  return CoreRegister::None;
}

/// The pointer pair and step of a load or store through X, Y or Z.
struct PointerAccess {
  unsigned Pair;
  int Step; // -1 pre-decrement, +1 post-increment, 0 neither
};

std::optional<PointerAccess> pointerAccess(Id Op) {
  switch (Op) {
  case Id::LdX:
  case Id::StX:
    return PointerAccess{reg::X, 0};
  case Id::LdXInc:
  case Id::StXInc:
    return PointerAccess{reg::X, 1};
  case Id::LdXDec:
  case Id::StXDec:
    return PointerAccess{reg::X, -1};
  case Id::LdYInc:
  case Id::StYInc:
    return PointerAccess{reg::Y, 1};
  case Id::LdYDec:
  case Id::StYDec:
    return PointerAccess{reg::Y, -1};
  case Id::LdZInc:
  case Id::StZInc:
    return PointerAccess{reg::Z, 1};
  case Id::LdZDec:
  case Id::StZDec:
    return PointerAccess{reg::Z, -1};
  default:
    return std::nullopt;
  }
}

/// The address a pointer access reads, the pointer stepped as it says.
NdVar stepPointer(State &S, const PointerAccess &P) {
  const NdVar Pointer = S.pair(P.Pair);
  if (P.Step < 0) {
    S.set(Pointer, S.op(NdOp::INT_SUB, Pointer, S.k(1, 2)));
    return S.dataAddress(Pointer);
  }
  NdVar Before = S.makeTemp(2);
  S.set(Before, Pointer);
  if (P.Step > 0)
    S.set(Pointer, S.op(NdOp::INT_ADD, Pointer, S.k(1, 2)));
  return S.dataAddress(Before);
}

/// Whether \p Reg is a byte of the pointer pair \p Pair.
bool inPair(unsigned Reg, unsigned Pair) { return Reg / 2 == Pair; }

/// ADD, ADC, SUB, SBC, CP and CPC and their immediate forms: \p Carry adds
/// or subtracts C as well, \p Write keeps the result.
void arithmetic(State &S, bool Subtract, bool Carry, unsigned D, const NdVar &B,
                bool Write) {
  const NdVar A = S.r(D);
  NdVar R;
  if (!Carry) {
    R = S.op(Subtract ? NdOp::INT_SUB : NdOp::INT_ADD, A, B);
    if (Subtract) {
      S.setFlag(reg::C, S.cmp(NdOp::INT_LESS, A, B));
      S.setFlag(reg::V, S.cmp(NdOp::INT_SBOR, A, B));
      S.setFlag(reg::H, S.cmp(NdOp::INT_LESS, S.op(NdOp::INT_AND, A, S.k(15)),
                              S.op(NdOp::INT_AND, B, S.k(15))));
      S.setFlag(reg::N, S.cmp(NdOp::INT_SLESS, R, S.k(0)));
      S.setFlag(reg::Z_, S.cmp(NdOp::INT_EQUAL, A, B));
      // The signed comparison of the operands, which N ^ V equals.
      S.setFlag(reg::S, S.cmp(NdOp::INT_SLESS, A, B));
    } else {
      S.setFlag(reg::C, S.cmp(NdOp::INT_CARRY, A, B));
      S.setFlag(reg::V, S.cmp(NdOp::INT_SOVF, A, B));
      S.setFlag(reg::H, S.cmp(NdOp::INT_CARRY, S.op(NdOp::INT_LEFT, A, S.k(4)),
                              S.op(NdOp::INT_LEFT, B, S.k(4))));
      S.signAndZero(R);
    }
  } else {
    // C as it came in: the flags below are written in turn.
    NdVar CarryIn = S.makeTemp(1);
    S.set(CarryIn, S.flag(reg::C));
    const NdVar Partial = S.op(Subtract ? NdOp::INT_SUB : NdOp::INT_ADD, A, B);
    R = S.op(Subtract ? NdOp::INT_SUB : NdOp::INT_ADD, Partial, CarryIn);
    // The sign of the result against the operands', bit 7.
    const NdVar Overflow = Subtract
                               ? S.op(NdOp::INT_AND, S.op(NdOp::INT_XOR, A, B),
                                      S.op(NdOp::INT_XOR, A, R))
                               : S.op(NdOp::INT_AND, S.op(NdOp::INT_XOR, A, R),
                                      S.op(NdOp::INT_XOR, B, R));
    S.setFlag(reg::V, S.cmp(NdOp::INT_SLESS, Overflow, S.k(0)));
    if (Subtract) {
      // A borrow: B is above A, or equal to it with a borrow in.
      const NdVar Equal = S.cmp(NdOp::INT_EQUAL, A, B);
      S.setFlag(reg::C, S.cmp(NdOp::BOOL_OR, S.cmp(NdOp::INT_LESS, A, B),
                              S.cmp(NdOp::BOOL_AND, Equal, CarryIn)));
      const NdVar LowA = S.op(NdOp::INT_AND, A, S.k(15));
      const NdVar LowB = S.op(NdOp::INT_AND, B, S.k(15));
      S.setFlag(reg::H,
                S.cmp(NdOp::BOOL_OR, S.cmp(NdOp::INT_LESS, LowA, LowB),
                      S.cmp(NdOp::BOOL_AND, S.cmp(NdOp::INT_EQUAL, LowA, LowB),
                            CarryIn)));
      // Z stays set only where every byte of a wider result is zero.
      S.setFlag(reg::N, S.cmp(NdOp::INT_SLESS, R, S.k(0)));
      S.setFlag(reg::Z_, S.cmp(NdOp::BOOL_AND, S.flag(reg::Z_),
                               S.cmp(NdOp::INT_EQUAL, R, S.k(0))));
      // N ^ V is the sign of A - B - C taken exactly: A below B as signed
      // numbers, or equal to it with a borrow in.
      S.setFlag(reg::S, S.cmp(NdOp::BOOL_OR, S.cmp(NdOp::INT_SLESS, A, B),
                              S.cmp(NdOp::BOOL_AND, Equal, CarryIn)));
    } else {
      S.setFlag(reg::C, S.cmp(NdOp::BOOL_OR, S.cmp(NdOp::INT_CARRY, A, B),
                              S.cmp(NdOp::INT_CARRY, Partial, CarryIn)));
      const NdVar HighA = S.op(NdOp::INT_LEFT, A, S.k(4));
      const NdVar HighB = S.op(NdOp::INT_LEFT, B, S.k(4));
      S.setFlag(reg::H,
                S.cmp(NdOp::BOOL_OR, S.cmp(NdOp::INT_CARRY, HighA, HighB),
                      S.cmp(NdOp::INT_CARRY, S.op(NdOp::INT_ADD, HighA, HighB),
                            S.op(NdOp::INT_LEFT, CarryIn, S.k(4)))));
      S.signAndZero(R);
    }
  }
  if (Write)
    S.set(S.out(D), R);
}

/// AND, OR, EOR and their immediate forms.
void logic(State &S, NdOp Opcode, unsigned D, const NdVar &B) {
  const NdVar R = S.op(Opcode, S.r(D), B);
  S.setFlag(reg::V, S.k(0));
  S.signAndZero(R);
  S.set(S.out(D), R);
}

/// The skip of CPSE, SBRC, SBRS, SBIC and SBIS: past the next instruction,
/// whose first word the decoder kept after the skip's own.
va_t skipTarget(const cs_insn &I) {
  const uint16_t Next = llvm::support::endian::read16le(I.bytes + I.size);
  return I.address + I.size + skippedBytes(Next);
}

std::optional<NdVar> skipCondition(State &S, const Instruction &I) {
  switch (I.Op) {
  case Id::Cpse:
    return S.cmp(NdOp::INT_EQUAL, S.r(I.D), S.r(I.R));
  case Id::Sbrc:
  case Id::Sbrs: {
    const NdVar Set = S.boolOf(S.bit(S.r(I.D), I.K));
    return I.Op == Id::Sbrs ? Set : S.op(NdOp::BOOL_NOT, Set);
  }
  case Id::Sbic:
  case Id::Sbis: {
    const NdVar Value =
        S.load(NdVar::dataAddress(reg::DataSpace + reg::IoBase + I.K, 4));
    const NdVar Set = S.boolOf(S.bit(Value, I.R));
    return I.Op == Id::Sbis ? Set : S.op(NdOp::BOOL_NOT, Set);
  }
  default:
    return std::nullopt;
  }
}

/// The code address a word address \p Word stands for, as an image address.
NdVar codeFromWord(State &S, const NdVar &Word) {
  return S.op(NdOp::INT_LEFT, S.widen(Word, 4), S.k(1, 4));
}

/// The target of IJMP and ICALL, or of EIJMP and EICALL with EIND.
NdVar indirectTarget(State &S, bool Extended) {
  NdVar Word = S.widen(S.pair(reg::Z), 4);
  if (Extended)
    Word = S.op(
        NdOp::INT_OR, Word,
        S.op(NdOp::INT_LEFT, S.widen(NdVar::reg(reg::EIND, 1), 4), S.k(16, 4)));
  return codeFromWord(S, Word);
}

/// A call leaves r1, the register that holds zero, zero.
void afterCall(State &S) { S.set(S.out(1), S.k(0)); }

/// The flash address LPM reads, from Z, and ELPM's with RAMPZ.
NdVar flashAddress(State &S, bool Extended) {
  NdVar Address = S.widen(S.pair(reg::Z), 4);
  if (Extended)
    Address = S.op(NdOp::INT_OR, Address,
                   S.op(NdOp::INT_LEFT, S.widen(NdVar::reg(reg::RAMPZ, 1), 4),
                        S.k(16, 4)));
  return Address;
}

/// Z, past the byte LPM Rd, Z+ read, with RAMPZ for ELPM.
void stepFlash(State &S, bool Extended) {
  if (!Extended) {
    S.set(S.pair(reg::Z), S.op(NdOp::INT_ADD, S.pair(reg::Z), S.k(1, 2)));
    return;
  }
  const NdVar Next = S.op(NdOp::INT_ADD, flashAddress(S, true), S.k(1, 4));
  S.set(S.pair(reg::Z), S.op(NdOp::SUBBYTES, Next, NdVar::scalar(0, 4), 2));
  S.set(NdVar::reg(reg::RAMPZ, 1), S.byteOf(Next, 2));
}

/// The product of MUL, MULS, MULSU and their fractional forms in r1:r0.
void multiply(State &S, const Instruction &I, bool SignedD, bool SignedR,
              bool Fractional) {
  const NdVar Product = S.op(NdOp::INT_MULT, S.widen(S.r(I.D), 2, SignedD),
                             S.widen(S.r(I.R), 2, SignedR));
  S.setFlag(reg::C, S.cmp(NdOp::INT_SLESS, Product, S.k(0, 2)));
  const NdVar R =
      Fractional ? S.op(NdOp::INT_LEFT, Product, S.k(1, 2)) : Product;
  S.setFlag(reg::Z_, S.cmp(NdOp::INT_EQUAL, R, S.k(0, 2)));
  S.set(S.pair(0), R);
}

} // namespace

bool skips(const Instruction &I) {
  return I.Op == Id::Cpse || I.Op == Id::Sbrc || I.Op == Id::Sbrs ||
         I.Op == Id::Sbic || I.Op == Id::Sbis;
}

unsigned skippedBytes(uint16_t Next) {
  // JMP (1001 010k kkkk 110k), CALL (... 111k), LDS and STS.
  const bool TwoWords = (Next & 0xFE0C) == 0x940C ||
                        (Next & 0xFE0F) == 0x9000 || (Next & 0xFE0F) == 0x9200;
  return TwoWords ? 4 : 2;
}

IntegerControl control(const Profile &Core, const cs_insn &Insn) {
  const std::optional<Instruction> I =
      decode(llvm::ArrayRef<uint8_t>(Insn.bytes, Insn.size), Core);
  if (!I)
    return {};
  const va_t PC = Insn.address;
  switch (I->Op) {
  case Id::Rjmp:
  case Id::Jmp:
    return {NdOp::BRANCH, *target(*I, PC)};
  case Id::Rcall:
    // `rcall .+0` makes room on the stack: it calls nothing.
    if (I->Offset == 0)
      return {};
    return {NdOp::CALL, *target(*I, PC)};
  case Id::Call:
    return {NdOp::CALL, *target(*I, PC)};
  case Id::Brbs:
  case Id::Brbc:
    return {NdOp::COND_BR, *target(*I, PC)};
  case Id::Cpse:
  case Id::Sbrc:
  case Id::Sbrs:
  case Id::Sbic:
  case Id::Sbis:
    return {NdOp::COND_BR, skipTarget(Insn)};
  case Id::Ijmp:
  case Id::Eijmp:
    return {NdOp::INDIR_BR};
  case Id::Icall:
  case Id::Eicall:
    return {NdOp::INDIR_CALL};
  case Id::Ret:
  case Id::Reti:
    return {NdOp::RETURN};
  default:
    return {};
  }
}

bool lift(const Profile &Core, const cs_insn &Insn, std::vector<LowOp> &Ops) {
  const std::optional<Instruction> Decoded =
      decode(llvm::ArrayRef<uint8_t>(Insn.bytes, Insn.size), Core);
  if (!Decoded || Decoded->Bytes != Insn.size)
    return false;
  const Instruction &I = *Decoded;
  const size_t Begin = Ops.size();
  State S(Insn.address, Insn.size, Ops);
  const auto Refuse = [&] {
    Ops.resize(Begin);
    return false;
  };
  const va_t PC = Insn.address;
  switch (I.Op) {
  case Id::Nop:
    return true;
  case Id::Sleep:
  case Id::Wdr:
  case Id::Break: {
    // A native operation by its name (integer_memory::AVRControlNames).
    const uint64_t Selector = I.Op == Id::Sleep ? 0 : I.Op == Id::Wdr ? 1 : 2;
    S.emitVoidIntrinsic(Intrinsic::AVRControl, {NdVar::scalar(Selector, 1)});
    return true;
  }
  case Id::Movw:
    S.set(S.pair(I.D / 2), S.pair(I.R / 2));
    return true;
  case Id::Mov:
    S.set(S.out(I.D), S.r(I.R));
    return true;
  case Id::Ldi:
    S.set(S.out(I.D), S.k(I.K));
    return true;
  case Id::Add:
  case Id::Adc:
    arithmetic(S, false, I.Op == Id::Adc, I.D, S.r(I.R), true);
    return true;
  case Id::Sub:
  case Id::Sbc:
    arithmetic(S, true, I.Op == Id::Sbc, I.D, S.r(I.R), true);
    return true;
  case Id::Subi:
  case Id::Sbci:
    arithmetic(S, true, I.Op == Id::Sbci, I.D, S.k(I.K), true);
    return true;
  case Id::Cp:
  case Id::Cpc:
    arithmetic(S, true, I.Op == Id::Cpc, I.D, S.r(I.R), false);
    return true;
  case Id::Cpi:
    arithmetic(S, true, false, I.D, S.k(I.K), false);
    return true;
  case Id::And:
    logic(S, NdOp::INT_AND, I.D, S.r(I.R));
    return true;
  case Id::Andi:
    logic(S, NdOp::INT_AND, I.D, S.k(I.K));
    return true;
  case Id::Or:
    logic(S, NdOp::INT_OR, I.D, S.r(I.R));
    return true;
  case Id::Ori:
    logic(S, NdOp::INT_OR, I.D, S.k(I.K));
    return true;
  case Id::Eor:
    logic(S, NdOp::INT_XOR, I.D, S.r(I.R));
    return true;
  case Id::Com: {
    const NdVar R = S.op(NdOp::INT_NOT, S.r(I.D));
    S.setFlag(reg::C, S.k(1));
    S.setFlag(reg::V, S.k(0));
    S.signAndZero(R);
    S.set(S.out(I.D), R);
    return true;
  }
  case Id::Neg: {
    const NdVar A = S.r(I.D);
    const NdVar R = S.op(NdOp::INT_SUB, S.k(0), A);
    S.setFlag(reg::C, S.boolOf(R));
    S.setFlag(reg::V, S.cmp(NdOp::INT_EQUAL, R, S.k(0x80)));
    S.setFlag(reg::H, S.boolOf(S.bit(S.op(NdOp::INT_OR, R, A), 3)));
    S.signAndZero(R);
    S.set(S.out(I.D), R);
    return true;
  }
  case Id::Inc:
  case Id::Dec: {
    const bool Up = I.Op == Id::Inc;
    const NdVar R = S.op(Up ? NdOp::INT_ADD : NdOp::INT_SUB, S.r(I.D), S.k(1));
    S.setFlag(reg::V, S.cmp(NdOp::INT_EQUAL, R, S.k(Up ? 0x80 : 0x7F)));
    S.signAndZero(R);
    S.set(S.out(I.D), R);
    return true;
  }
  case Id::Lsr:
  case Id::Ror:
  case Id::Asr: {
    const NdVar A = S.r(I.D);
    const NdVar Out = S.bit(A, 0);
    NdVar R =
        S.op(I.Op == Id::Asr ? NdOp::INT_ASHR : NdOp::INT_RIGHT, A, S.k(1));
    if (I.Op == Id::Ror)
      R = S.op(NdOp::INT_OR, R, S.op(NdOp::INT_LEFT, S.flag(reg::C), S.k(7)));
    const NdVar N = S.cmp(NdOp::INT_SLESS, R, S.k(0));
    S.setFlag(reg::C, Out);
    S.setFlag(reg::N, N);
    S.setFlag(reg::V, S.cmp(NdOp::BOOL_XOR, N, Out));
    S.setFlag(reg::S, S.cmp(NdOp::BOOL_XOR, N, S.flag(reg::V)));
    S.setFlag(reg::Z_, S.cmp(NdOp::INT_EQUAL, R, S.k(0)));
    S.set(S.out(I.D), R);
    return true;
  }
  case Id::Swap: {
    const NdVar A = S.r(I.D);
    S.set(S.out(I.D), S.op(NdOp::INT_OR, S.op(NdOp::INT_LEFT, A, S.k(4)),
                           S.op(NdOp::INT_RIGHT, A, S.k(4))));
    return true;
  }
  case Id::Adiw:
  case Id::Sbiw: {
    const NdVar P = S.pair(I.D / 2);
    const NdVar K = S.k(I.K, 2);
    const bool Up = I.Op == Id::Adiw;
    const NdVar R = S.op(Up ? NdOp::INT_ADD : NdOp::INT_SUB, P, K);
    S.setFlag(reg::C, S.cmp(Up ? NdOp::INT_CARRY : NdOp::INT_LESS, P, K));
    S.setFlag(reg::V, S.cmp(Up ? NdOp::INT_SOVF : NdOp::INT_SBOR, P, K));
    S.signAndZero(R);
    S.set(P, R);
    return true;
  }
  case Id::Mul:
    multiply(S, I, false, false, false);
    return true;
  case Id::Muls:
    multiply(S, I, true, true, false);
    return true;
  case Id::Mulsu:
    multiply(S, I, true, false, false);
    return true;
  case Id::Fmul:
    multiply(S, I, false, false, true);
    return true;
  case Id::Fmuls:
    multiply(S, I, true, true, true);
    return true;
  case Id::Fmulsu:
    multiply(S, I, true, false, true);
    return true;
  case Id::Bset:
  case Id::Bclr:
    S.setFlag(I.K, S.k(I.Op == Id::Bset ? 1 : 0));
    return true;
  case Id::Bst:
    S.setFlag(reg::T, S.bit(S.r(I.D), I.K));
    return true;
  case Id::Bld: {
    const NdVar Cleared =
        S.op(NdOp::INT_AND, S.r(I.D), S.k(~(1u << I.K) & 0xFF));
    S.set(S.out(I.D), S.op(NdOp::INT_OR, Cleared,
                           S.op(NdOp::INT_LEFT, S.flag(reg::T), S.k(I.K))));
    return true;
  }
  case Id::In: {
    const CoreRegister R = ioRegister(I.K);
    S.set(S.out(I.D), R != CoreRegister::None
                          ? readCore(S, R)
                          : S.load(NdVar::dataAddress(
                                reg::DataSpace + reg::IoBase + I.K, 4)));
    return true;
  }
  case Id::Out: {
    const CoreRegister R = ioRegister(I.K);
    if (R != CoreRegister::None)
      writeCore(S, R, S.r(I.R));
    else
      S.store(NdVar::dataAddress(reg::DataSpace + reg::IoBase + I.K, 4),
              S.r(I.R));
    return true;
  }
  case Id::Sbi:
  case Id::Cbi: {
    const NdVar Address =
        NdVar::dataAddress(reg::DataSpace + reg::IoBase + I.K, 4);
    const NdVar Value = S.load(Address);
    S.store(Address, I.Op == Id::Sbi ? S.op(NdOp::INT_OR, Value, S.k(1u << I.R))
                                     : S.op(NdOp::INT_AND, Value,
                                            S.k(~(1u << I.R) & 0xFF)));
    return true;
  }
  case Id::Lds:
  case Id::Sts: {
    const std::optional<CoreRegister> R = dataRegister(I.K);
    if (!R)
      return Refuse();
    if (I.Op == Id::Lds)
      S.set(S.out(I.D),
            *R != CoreRegister::None
                ? readCore(S, *R)
                : S.load(NdVar::dataAddress(reg::DataSpace + I.K, 4)));
    else if (*R != CoreRegister::None)
      writeCore(S, *R, S.r(I.R));
    else
      S.store(NdVar::dataAddress(reg::DataSpace + I.K, 4), S.r(I.R));
    return true;
  }
  case Id::LddY:
  case Id::LddZ:
  case Id::StdY:
  case Id::StdZ: {
    const unsigned Pair =
        I.Op == Id::LddY || I.Op == Id::StdY ? reg::Y : reg::Z;
    const NdVar Address =
        S.op(NdOp::INT_ADD, S.dataAddress(S.pair(Pair)), S.k(I.K, 4));
    if (I.Op == Id::LddY || I.Op == Id::LddZ)
      S.set(S.out(I.D), S.load(Address));
    else
      S.store(Address, S.r(I.R));
    return true;
  }
  case Id::Push:
    // The register itself, as a save of it names it.
    S.set(S.sp(), S.op(NdOp::INT_SUB, S.sp(), S.k(1, 4)));
    S.store(S.sp(), NdVar::reg(reg::r(I.R), 1));
    return true;
  case Id::Pop:
    S.set(S.out(I.D), S.load(S.sp()));
    S.set(S.sp(), S.op(NdOp::INT_ADD, S.sp(), S.k(1, 4)));
    return true;
  case Id::Lpm:
    S.set(S.out(0), S.load(flashAddress(S, false)));
    return true;
  case Id::Elpm:
    S.set(S.out(0), S.load(flashAddress(S, true)));
    return true;
  case Id::LpmZ:
  case Id::LpmZInc:
  case Id::ElpmZ:
  case Id::ElpmZInc: {
    const bool Extended = I.Op == Id::ElpmZ || I.Op == Id::ElpmZInc;
    const bool Step = I.Op == Id::LpmZInc || I.Op == Id::ElpmZInc;
    // The manual leaves loading a byte of Z while stepping it undefined.
    if (Step && inPair(I.D, reg::Z))
      return Refuse();
    const NdVar Value = S.load(flashAddress(S, Extended));
    if (Step)
      stepFlash(S, Extended);
    S.set(S.out(I.D), Value);
    return true;
  }
  case Id::Rjmp:
  case Id::Jmp:
    S.emit(NdOp::BRANCH, {}, {NdVar::codeAddress(*target(I, PC), 4)});
    return true;
  case Id::Rcall:
  case Id::Call:
    if (I.Op == Id::Rcall && I.Offset == 0) {
      // `rcall .+0` pushes its return address and goes on: room on the
      // stack. The address is a word address, its high byte lowest.
      const uint32_t Return = (PC + I.Bytes) / 2;
      for (unsigned K = 0; K < Core.returnAddressBytes(); ++K) {
        S.set(S.sp(), S.op(NdOp::INT_SUB, S.sp(), S.k(1, 4)));
        S.store(S.sp(), S.k((Return >> (8 * K)) & 0xFF));
      }
      return true;
    }
    S.emit(NdOp::CALL, S.pair(12), {NdVar::codeAddress(*target(I, PC), 4)});
    afterCall(S);
    return true;
  case Id::Icall:
  case Id::Eicall:
    S.emit(NdOp::INDIR_CALL, S.pair(12),
           {indirectTarget(S, I.Op == Id::Eicall)});
    afterCall(S);
    return true;
  case Id::Ijmp:
  case Id::Eijmp:
    S.emit(NdOp::INDIR_BR, {}, {indirectTarget(S, I.Op == Id::Eijmp)});
    return true;
  case Id::Ret:
    // The return address is the caller's, on the stack: the result, if any,
    // is what the convention's registers hold.
    S.emit(NdOp::RETURN, {}, {});
    return true;
  case Id::Reti:
    // An interrupt handler's return enables interrupts again.
    S.setFlag(reg::I, S.k(1));
    S.emit(NdOp::RETURN, {}, {});
    return true;
  case Id::Brbs:
  case Id::Brbc: {
    NdVar Condition = S.boolOf(S.flag(I.K));
    if (I.Op == Id::Brbc)
      Condition = S.op(NdOp::BOOL_NOT, Condition);
    S.emit(NdOp::COND_BR, {},
           {NdVar::codeAddress(*target(I, PC), 4), Condition});
    return true;
  }
  case Id::Cpse:
  case Id::Sbrc:
  case Id::Sbrs:
  case Id::Sbic:
  case Id::Sbis: {
    const std::optional<NdVar> Condition = skipCondition(S, I);
    S.emit(NdOp::COND_BR, {},
           {NdVar::codeAddress(skipTarget(Insn), 4), *Condition});
    return true;
  }
  default:
    break;
  }
  // The pointer forms, with the undefined ones that load or store a byte of
  // the pointer they step refused.
  if (const std::optional<PointerAccess> P = pointerAccess(I.Op)) {
    const bool Load = I.Layout == Form::LoadPtr;
    const unsigned Reg = Load ? I.D : I.R;
    if (P->Step && inPair(Reg, P->Pair))
      return Refuse();
    const NdVar Address = stepPointer(S, *P);
    if (Load)
      S.set(S.out(I.D), S.load(Address));
    else
      S.store(Address, S.r(I.R));
    return true;
  }
  // SPM, DES and the XMEGA's read-modify-write instructions.
  return Refuse();
}

namespace {

/// The 16-bit value of the pair whose low register is \p Low.
NdVar pairOf(unsigned Low) { return State::pair(Low / 2); }

/// The high byte of a 16-bit value.
NdVar high(State &S, const NdVar &V) { return S.byteOf(V, 1); }

/// H of an addition's high bytes \p A and \p B with the carry \p In of the
/// low ones: the carry out of their low nibbles.
NdVar halfCarry(State &S, const NdVar &A, const NdVar &B, const NdVar &In) {
  const NdVar HighA = S.op(NdOp::INT_LEFT, A, S.k(4));
  const NdVar HighB = S.op(NdOp::INT_LEFT, B, S.k(4));
  return S.cmp(NdOp::BOOL_OR, S.cmp(NdOp::INT_CARRY, HighA, HighB),
               S.cmp(NdOp::INT_CARRY, S.op(NdOp::INT_ADD, HighA, HighB),
                     S.op(NdOp::INT_LEFT, In, S.k(4))));
}

/// H of a subtraction's high bytes with the borrow \p In of the low ones.
NdVar halfBorrow(State &S, const NdVar &A, const NdVar &B, const NdVar &In) {
  const NdVar LowA = S.op(NdOp::INT_AND, A, S.k(15));
  const NdVar LowB = S.op(NdOp::INT_AND, B, S.k(15));
  return S.cmp(NdOp::BOOL_OR, S.cmp(NdOp::INT_LESS, LowA, LowB),
               S.cmp(NdOp::BOOL_AND, S.cmp(NdOp::INT_EQUAL, LowA, LowB), In));
}

/// A 16-bit addition or subtraction of the pair \p P and \p Q, with C as
/// it came in where \p CarryIn: the flags as the second instruction of the
/// pair leaves them, which sets them from the high bytes, Z for a
/// subtraction from both.
void pairArithmetic(State &S, bool Subtract, bool CarryIn, unsigned D,
                    const NdVar &P, const NdVar &Q, bool Write) {
  NdVar In = S.makeTemp(1);
  S.set(In, CarryIn ? S.flag(reg::C) : S.k(0));
  const NdOp Opcode = Subtract ? NdOp::INT_SUB : NdOp::INT_ADD;
  const NdVar Partial = S.op(Opcode, P, Q);
  const NdVar R = CarryIn ? S.op(Opcode, Partial, S.widen(In, 2)) : Partial;
  // The carry or borrow into the high bytes, from the low ones.
  const NdVar LowP = S.byteOf(P, 0), LowQ = S.byteOf(Q, 0);
  NdVar Inner;
  if (Subtract)
    Inner =
        S.cmp(NdOp::BOOL_OR, S.cmp(NdOp::INT_LESS, LowP, LowQ),
              S.cmp(NdOp::BOOL_AND, S.cmp(NdOp::INT_EQUAL, LowP, LowQ), In));
  else
    Inner = S.cmp(NdOp::BOOL_OR, S.cmp(NdOp::INT_CARRY, LowP, LowQ),
                  S.cmp(NdOp::INT_CARRY, S.op(NdOp::INT_ADD, LowP, LowQ), In));
  S.setFlag(reg::H, Subtract ? halfBorrow(S, high(S, P), high(S, Q), Inner)
                             : halfCarry(S, high(S, P), high(S, Q), Inner));
  if (!CarryIn) {
    S.setFlag(reg::C, S.cmp(Subtract ? NdOp::INT_LESS : NdOp::INT_CARRY, P, Q));
    S.setFlag(reg::V, S.cmp(Subtract ? NdOp::INT_SBOR : NdOp::INT_SOVF, P, Q));
  } else if (Subtract) {
    S.setFlag(reg::C,
              S.cmp(NdOp::BOOL_OR, S.cmp(NdOp::INT_LESS, P, Q),
                    S.cmp(NdOp::BOOL_AND, S.cmp(NdOp::INT_EQUAL, P, Q), In)));
    S.setFlag(reg::V, S.cmp(NdOp::INT_SLESS,
                            S.op(NdOp::INT_AND, S.op(NdOp::INT_XOR, P, Q),
                                 S.op(NdOp::INT_XOR, P, R)),
                            S.k(0, 2)));
  } else {
    S.setFlag(reg::C, S.cmp(NdOp::BOOL_OR, S.cmp(NdOp::INT_CARRY, P, Q),
                            S.cmp(NdOp::INT_CARRY, Partial, S.widen(In, 2))));
    S.setFlag(reg::V, S.cmp(NdOp::INT_SLESS,
                            S.op(NdOp::INT_AND, S.op(NdOp::INT_XOR, P, R),
                                 S.op(NdOp::INT_XOR, Q, R)),
                            S.k(0, 2)));
  }
  S.setFlag(reg::N, S.cmp(NdOp::INT_SLESS, R, S.k(0, 2)));
  if (Subtract) {
    // Z stays set only where every byte is zero; S is the comparison of
    // the operands taken exactly.
    const NdVar Zero = S.cmp(NdOp::INT_EQUAL, R, S.k(0, 2));
    S.setFlag(reg::Z_,
              CarryIn ? S.cmp(NdOp::BOOL_AND, S.flag(reg::Z_), Zero) : Zero);
    S.setFlag(
        reg::S,
        CarryIn ? S.cmp(NdOp::BOOL_OR, S.cmp(NdOp::INT_SLESS, P, Q),
                        S.cmp(NdOp::BOOL_AND, S.cmp(NdOp::INT_EQUAL, P, Q), In))
                : S.cmp(NdOp::INT_SLESS, P, Q));
  } else {
    S.setFlag(reg::Z_, S.cmp(NdOp::INT_EQUAL, high(S, R), S.k(0)));
    S.setFlag(reg::S, S.cmp(NdOp::BOOL_XOR, S.flag(reg::N), S.flag(reg::V)));
  }
  if (Write)
    S.set(pairOf(D), R);
}

/// A 16-bit shift by one of the pair at \p D: right, logical or
/// arithmetic, or left, with C shifted in where \p CarryIn; the flags as
/// the last instruction, ROR on the low byte or ROL on the high one, leaves
/// them.
void pairShift(State &S, bool Right, bool Arithmetic, bool CarryIn,
               unsigned D) {
  const NdVar P = pairOf(D);
  NdVar In = S.makeTemp(1);
  S.set(In, CarryIn ? S.flag(reg::C) : S.k(0));
  NdVar R, Out, Byte;
  if (Right) {
    R = S.op(Arithmetic ? NdOp::INT_ASHR : NdOp::INT_RIGHT, P, S.k(1, 2));
    if (CarryIn)
      R = S.op(NdOp::INT_OR, R,
               S.op(NdOp::INT_LEFT, S.widen(In, 2), S.k(15, 2)));
    Out = S.byteOf(S.op(NdOp::INT_AND, P, S.k(1, 2)), 0);
    Byte = S.byteOf(R, 0);
  } else {
    R = S.op(NdOp::INT_LEFT, P, S.k(1, 2));
    if (CarryIn)
      R = S.op(NdOp::INT_OR, R, S.widen(In, 2));
    Out = S.byteOf(S.op(NdOp::INT_RIGHT, P, S.k(15, 2)), 0);
    Byte = high(S, R);
    // ROL adds the high byte to itself: H is its bit 3 carried.
    S.setFlag(reg::H, S.bit(high(S, P), 3));
  }
  const NdVar N = S.cmp(NdOp::INT_SLESS, Byte, S.k(0));
  S.setFlag(reg::C, Out);
  S.setFlag(reg::N, N);
  S.setFlag(reg::V, S.cmp(NdOp::BOOL_XOR, N, Out));
  S.setFlag(reg::S, S.cmp(NdOp::BOOL_XOR, N, S.flag(reg::V)));
  S.setFlag(reg::Z_, S.cmp(NdOp::INT_EQUAL, Byte, S.k(0)));
  S.set(P, R);
}

} // namespace

namespace {

/// The stack pointer written a byte at a time, the high one first and SREG
/// restored between them, as code that moves the stack pointer with
/// interrupts off does: one write of the 16-bit data address, whose image
/// address keeps the data space's place.
unsigned liftStackPointerWrite(va_t Address, llvm::ArrayRef<Instruction> Run,
                               std::vector<LowOp> &Ops) {
  const auto Writes = [](const Instruction &I, unsigned Io) {
    return I.Op == Id::Out && I.K == Io;
  };
  if (Run.size() < 2 || !Writes(Run[0], reg::IoSPH) || Run[0].R % 2 == 0)
    return 0;
  const unsigned Low = Run[0].R - 1;
  unsigned Count = 0;
  if (Writes(Run[1], reg::IoSPL) && Run[1].R == Low)
    Count = 2;
  else if (Run.size() >= 3 && Writes(Run[1], reg::IoSREG) &&
           Writes(Run[2], reg::IoSPL) && Run[2].R == Low)
    Count = 3;
  if (!Count)
    return 0;
  State S(Address, Run[0].Bytes, Ops);
  if (Count == 3)
    setSREG(S, S.r(Run[1].R));
  S.set(State::sp(),
        S.op(NdOp::INT_ADD, S.dataAddress(State::pair(Low / 2)), S.k(1, 4)));
  return Count;
}

bool liftPair(const Profile &Core, va_t Address, const Instruction &First,
              const Instruction &Second, std::vector<LowOp> &Ops) {
  (void)Core;
  const size_t Begin = Ops.size();
  State S(Address, First.Bytes, Ops);
  // The two instructions name the bytes of the same pairs: the first the
  // low ones and the second the high ones, but for a right shift, which
  // starts at the high byte.
  const bool Paired = First.D % 2 == 0 && Second.D == First.D + 1;
  const bool PairedR = First.R % 2 == 0 && Second.R == First.R + 1;
  const Id A = First.Op, B = Second.Op;
  const auto Done = [&] { return Ops.size() > Begin; };
  // LSL or ROL of the low byte, then ROL of the high one: ADD or ADC of
  // each register with itself.
  if ((A == Id::Add || A == Id::Adc) && B == Id::Adc && First.D == First.R &&
      Second.D == Second.R && Paired) {
    pairShift(S, false, false, A == Id::Adc, First.D);
    return Done();
  }
  if ((A == Id::Add || A == Id::Adc) && B == Id::Adc && Paired && PairedR) {
    pairArithmetic(S, false, A == Id::Adc, First.D, pairOf(First.D),
                   pairOf(First.R), true);
    return Done();
  }
  if ((A == Id::Sub || A == Id::Sbc) && B == Id::Sbc && Paired && PairedR) {
    pairArithmetic(S, true, A == Id::Sbc, First.D, pairOf(First.D),
                   pairOf(First.R), true);
    return Done();
  }
  if ((A == Id::Cp || A == Id::Cpc) && B == Id::Cpc && Paired && PairedR) {
    pairArithmetic(S, true, A == Id::Cpc, First.D, pairOf(First.D),
                   pairOf(First.R), false);
    return Done();
  }
  if ((A == Id::Subi || A == Id::Sbci) && B == Id::Sbci && Paired) {
    pairArithmetic(S, true, A == Id::Sbci, First.D, pairOf(First.D),
                   S.k(First.K | (Second.K << 8), 2), true);
    return Done();
  }
  if (A == Id::Cpi && B == Id::Cpc && Paired) {
    // The high byte compared is a register's: r1 where it is zero.
    const NdVar Q = S.op(NdOp::CONCAT, S.r(Second.R), S.k(First.K), 2);
    pairArithmetic(S, true, false, First.D, pairOf(First.D), Q, false);
    return Done();
  }
  // LSR, ASR or ROR of the high byte, then ROR of the low one.
  if ((A == Id::Lsr || A == Id::Asr || A == Id::Ror) && B == Id::Ror &&
      First.D % 2 == 1 && Second.D == First.D - 1) {
    pairShift(S, true, A == Id::Asr, A == Id::Ror, Second.D);
    return Done();
  }
  // A pair loaded from two data addresses one after the other, the low byte
  // first, or stored to them, the high byte first, as a 16-bit access of a
  // C program does both.
  const auto Plain = [](uint32_t Address) {
    return dataRegister(Address) == CoreRegister::None;
  };
  if (A == Id::Lds && B == Id::Lds && Paired && Second.K == First.K + 1 &&
      Plain(First.K) && Plain(Second.K)) {
    S.set(pairOf(First.D),
          S.load(NdVar::dataAddress(reg::DataSpace + First.K, 4), 2));
    return Done();
  }
  if (A == Id::Sts && B == Id::Sts && Second.R % 2 == 0 &&
      First.R == Second.R + 1 && First.K == Second.K + 1 && Plain(First.K) &&
      Plain(Second.K)) {
    S.store(NdVar::dataAddress(reg::DataSpace + Second.K, 4), pairOf(Second.R));
    return Done();
  }
  if (A == Id::In && B == Id::In && Paired && Second.K == First.K + 1) {
    const CoreRegister Low = ioRegister(First.K);
    const CoreRegister High = ioRegister(Second.K);
    if (Low == CoreRegister::SPL && High == CoreRegister::SPH) {
      // The stack pointer's data address: its image address's low half.
      NdVar Value = S.makeTemp(2);
      S.emit(NdOp::SUBBYTES, Value, {stackDataAddress(S), NdVar::scalar(0, 4)});
      S.set(pairOf(First.D), Value);
      return Done();
    }
    if (Low == CoreRegister::None && High == CoreRegister::None) {
      S.set(
          pairOf(First.D),
          S.load(NdVar::dataAddress(reg::DataSpace + reg::IoBase + First.K, 4),
                 2));
      return Done();
    }
  }
  if (A == Id::Out && B == Id::Out && Second.R % 2 == 0 &&
      First.R == Second.R + 1 && First.K == Second.K + 1 &&
      ioRegister(First.K) == CoreRegister::None &&
      ioRegister(Second.K) == CoreRegister::None) {
    S.store(NdVar::dataAddress(reg::DataSpace + reg::IoBase + Second.K, 4),
            pairOf(Second.R));
    return Done();
  }
  const auto Base = [](Id Op) -> std::optional<unsigned> {
    switch (Op) {
    case Id::LddY:
    case Id::StdY:
      return reg::Y;
    case Id::LddZ:
    case Id::StdZ:
      return reg::Z;
    default:
      return std::nullopt;
    }
  };
  // Through Y or Z and a displacement. A load into the pointer's own bytes
  // moves the second load's address; it stays two.
  if ((A == Id::LddY || A == Id::LddZ) && B == A && Paired &&
      Second.K == First.K + 1 && !inPair(First.D, *Base(A))) {
    const NdVar Address =
        S.op(NdOp::INT_ADD, S.dataAddress(S.pair(*Base(A))), S.k(First.K, 4));
    S.set(pairOf(First.D), S.load(Address, 2));
    return Done();
  }
  if ((A == Id::StdY || A == Id::StdZ) && B == A && Second.R % 2 == 0 &&
      First.R == Second.R + 1 && First.K == Second.K + 1) {
    const NdVar Address =
        S.op(NdOp::INT_ADD, S.dataAddress(S.pair(*Base(A))), S.k(Second.K, 4));
    S.store(Address, pairOf(Second.R));
    return Done();
  }
  // Through a pointer stepped past the low byte, then the high one read
  // where it ends, stepped past it too or left there.
  if (const std::optional<PointerAccess> P = pointerAccess(A);
      P && P->Step > 0 && First.Layout == Form::LoadPtr && Paired &&
      !inPair(First.D, P->Pair)) {
    const std::optional<PointerAccess> Q = pointerAccess(B);
    const bool Stepped = Q && Q->Pair == P->Pair && Q->Step > 0 &&
                         Second.Layout == Form::LoadPtr;
    const bool Left = (P->Pair == reg::X && B == Id::LdX) ||
                      (P->Pair == reg::Y && B == Id::LddY && !Second.K) ||
                      (P->Pair == reg::Z && B == Id::LddZ && !Second.K);
    if (Stepped || Left) {
      const NdVar Pointer = S.pair(P->Pair);
      NdVar Before = S.makeTemp(2);
      S.set(Before, Pointer);
      S.set(Pointer, S.op(NdOp::INT_ADD, Pointer, S.k(Stepped ? 2 : 1, 2)));
      S.set(pairOf(First.D), S.load(S.dataAddress(Before), 2));
      return Done();
    }
  }
  if (A == Id::Ldi && B == Id::Ldi && Paired) {
    S.set(pairOf(First.D), S.k(First.K | (Second.K << 8), 2));
    return Done();
  }
  if (A == Id::Mov && B == Id::Mov && Paired && PairedR) {
    S.set(pairOf(First.D), pairOf(First.R));
    return Done();
  }
  Ops.resize(Begin);
  return false;
}

} // namespace

unsigned liftRun(const Profile &Core, va_t Address,
                 llvm::ArrayRef<Instruction> Run, std::vector<LowOp> &Ops) {
  if (Run.size() < 2)
    return 0;
  if (const unsigned Count = liftStackPointerWrite(Address, Run, Ops))
    return Count;
  return liftPair(Core, Address, Run[0], Run[1], Ops) ? 2 : 0;
}

bool interruptHandler(llvm::StringRef Name,
                      llvm::ArrayRef<uint16_t> ReturnWords) {
  return Name.starts_with("__vector_") ||
         llvm::is_contained(ReturnWords, ReturnFromInterruptWord);
}

} // namespace neverd::avr
