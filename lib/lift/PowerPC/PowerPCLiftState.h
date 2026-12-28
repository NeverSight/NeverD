//===- PowerPCLiftState.h - One PowerPC instruction being lifted -*- C++
//-*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// The opcode fields the PowerPC lifter's files name, and the operations each
/// of them emits for one instruction: condition fields, the exception
/// register, storage transfers and the results the ISA leaves undefined.
///
//===----------------------------------------------------------------------===//

#ifndef NEVERD_LIB_LIFT_POWERPC_POWERPCLIFTSTATE_H
#define NEVERD_LIB_LIFT_POWERPC_POWERPCLIFTSTATE_H

#include "../IntegerLiftState.h"

#include "neverd/decode/Decoder.h"
#include "neverd/ir/low/LowUndefinedEffects.h"

#include "llvm/Support/MathExtras.h"

#include <cstdint>
#include <optional>

namespace neverd::ppc {
using namespace integerreg::ppc;

namespace opcode {
enum : unsigned {
#define NEVERD_PPC_OPCODE(Name, Value) Name = Value,
#include "PowerPCIntegerOpcodes.def"
#define NEVERD_PPC_OPCODE(Name, Value) Name = Value,
#include "PowerPCFloatingOpcodes.def"
};
} // namespace opcode

struct State : IntegerLiftState {
  using IntegerLiftState::IntegerLiftState;
  /// The draft of the instruction's undefined-output record, when one is
  /// asked for, and whether the form lifted names all its undefined bits.
  LowInstructionUndefinedEffects *UndefinedEffects = nullptr;
  bool UndefinedAudited = false;
  /// The addresses the instruction holds a half of.
  llvm::ArrayRef<RelocatedAddressOperand> Relocs;
  /// Bits \p BitOffset to \p BitOffset + \p BitCount of \p Output, as the
  /// operations emitted so far leave it, are the ISA's to choose.
  void recordUndefinedBits(NdVar Output, uint16_t BitOffset,
                           uint16_t BitCount) {
    if (UndefinedEffects && BitCount)
      UndefinedEffects->Effects.push_back(
          {Ops.size() - OpsStart, Output, BitOffset, BitCount, std::nullopt});
  }
  NdVar special(uint64_t Offset) { return NdVar::reg(Offset, Width); }
  NdVar cr(unsigned Bit) { return NdVar::reg(crBit(Bit), 1); }
  NdVar bit(NdVar X, unsigned N) {
    return resize(op(NdOp::INT_AND,
                     op(NdOp::INT_RIGHT, X, NdVar::scalar(N, X.Size)),
                     NdVar::scalar(1, X.Size)),
                  1);
  }
  void compare(unsigned Field, NdVar A, NdVar B, bool Signed) {
    NdOp Less = Signed ? NdOp::INT_SLESS : NdOp::INT_LESS;
    emit(Less, cr(Field * 4 + CRLT), {A, B});
    emit(Less, cr(Field * 4 + CRGT), {B, A});
    emit(NdOp::INT_EQUAL, cr(Field * 4 + CREQ), {A, B});
    emit(NdOp::COPY, cr(Field * 4 + CRSO), {bit(special(XER), XERSO)});
  }
  void result(unsigned D, NdVar V, bool Record) {
    emit(NdOp::COPY, reg(D), {V});
    if (Record)
      compare(0, reg(D), imm(0), true);
  }
  void transfer(unsigned T, NdVar EA, unsigned Bytes, bool Store, bool Signed,
                bool Reversed = false) {
    NdVar V = Store ? resize(reg(T), Bytes) : load(EA, Bytes);
    if (Reversed)
      V = byteSwap(V);
    if (Store)
      emit(NdOp::STORE, {}, {EA, V});
    else
      result(T, resize(V, Width, Signed), false);
  }
  NdVar inverse(NdVar V) {
    return op(
        NdOp::INT_XOR, V,
        NdVar::scalar(llvm::maskTrailingOnes<uint64_t>(V.Size * 8), V.Size));
  }
  void xerBit(unsigned N, NdVar V) {
    NdVar Old = op(NdOp::INT_AND, special(XER), imm(~(uint64_t(1) << N)));
    NdVar New = op(NdOp::INT_LEFT, resize(V, Width), imm(N));
    emit(NdOp::INT_OR, special(XER), {Old, New});
  }
  void overflow(NdVar V) {
    xerBit(XEROV, V);
    xerBit(XERSO, op(NdOp::BOOL_OR, bit(special(XER), XERSO), V, 1));
  }
  void fixedPointResult(unsigned T, Intrinsic Id, NdVar X, NdVar Y,
                        bool Record) {
    emitIntrinsic(Id, reg(T), {X, Y});
    if (!Record)
      return;
    // The recorded comparison belongs to this execution. Its three bits and
    // the upper GPR word may all be unspecified in 64-bit mode.
    const NdVar CR = makeTemp(Width);
    emit(NdOp::COPY, CR, {makeTemp(Width)});
    for (unsigned I = 0; I != CRSO; ++I)
      emit(NdOp::COPY, cr(I), {bit(CR, crShift(I))});
    emit(NdOp::COPY, cr(CRSO), {bit(special(XER), XERSO)});
  }
};

/// Lift the scalar floating-point instruction \p Word, a load or store of a
/// floating register among them. False for any other instruction and for a
/// form or a value of the machine that is not modelled.
bool liftFloating(State &S, uint32_t Word);

} // namespace neverd::ppc

#endif // NEVERD_LIB_LIFT_POWERPC_POWERPCLIFTSTATE_H
