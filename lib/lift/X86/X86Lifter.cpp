//===- X86Lifter.cpp - x86/x64 lifter dispatch & helpers ----------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// Main dispatch for x86/x64 instruction lifting, plus operand helpers and
/// flag emission shared by every category file.
///
//===----------------------------------------------------------------------===//

#include "neverd/lift/X86/X86Lifter.h"

#include "X86BitTestUndefined.h"
#include "X86CompatibilityReturnUndefined.h"
#include "X86DecimalAdjustAudit.h"
#include "X86DivisionUndefined.h"
#include "X86DoubleShiftUndefined.h"
#include "X86LegacyVectorMoveAudit.h"
#include "X86LiftADX.h"
#include "X86LiftBEXTR.h"
#include "X86LiftBMI2.h"
#include "X86LiftBMILogic.h"
#include "X86LiftBitCount.h"
#include "X86LiftDetail.h"
#include "X86LiftTBM.h"
#include "X86MultiplyUndefined.h"
#include "X86NativeStateAudit.h"
#include "X86OpaqueStateAudit.h"
#include "X86RegisterMoveUndefined.h"
#include "X86ShiftUndefined.h"
#include "X86UndefinedFlagAudit.h"
#include "X86XaddAudit.h"

#include "neverd/decode/Decoder.h"
#include "neverd/ir/intrinsics/X86/X86Interrupts.h"
#include "neverd/lift/X86/X86MpxEncoding.h"
#include "neverd/support/ISAEncoding.h"

#include "llvm/ADT/ScopeExit.h"
#include "llvm/ADT/StringExtras.h"
#include "llvm/Support/Debug.h"
#include "llvm/Support/SHA256.h"
#include "llvm/Support/raw_ostream.h"

#include <algorithm>
#include <cstring>
#include <limits>

#define DEBUG_TYPE "neverd-lift-x86"

namespace neverd {

// ===----------------------------------------------------------------------===//
// X86Lifter construction
// ===----------------------------------------------------------------------===//

X86Lifter::X86Lifter(Arch A) : TargetArch(A) {}

// ===----------------------------------------------------------------------===//
// LiftState helpers
// ===----------------------------------------------------------------------===//

NdVar X86Lifter::LiftState::computeEA(const cs_x86_op &MemOp,
                                      bool ForMemoryAccess,
                                      bool SegmentOffset) {
  const uint16_t ArithmeticSize =
      AddressSize == 2 || AddressSize == 4 || AddressSize == 8 ? AddressSize
                                                               : uint16_t{8};
  const bool SegmentRelative =
      SegmentOffset || (ForMemoryAccess && memoryAddressSpace(MemOp) !=
                                               NdMemoryAddressSpace::Default);
  const bool HasIndex = !isNoSibIndex(MemOp.mem.index, AddressSize);
  NdVar EA = makeTemp(ArithmeticSize);
  bool First = true;
  bool ConsumedDisplacement = false;
  auto AtAddressWidth = [&](NdVar V) {
    if (V.Size == ArithmeticSize)
      return V;
    if (V.isConst()) {
      const uint64_t Original = V.Offset;
      if (ArithmeticSize < 8) {
        const unsigned Bits = ArithmeticSize * 8;
        const uint64_t Mask = (uint64_t{1} << Bits) - 1;
        const uint64_t Narrow = Original & Mask;
        V.Offset = Narrow;
      }
      V.Size = ArithmeticSize;
      if (V.Offset != Original &&
          V.Provenance != ConstantAddressProvenance::Unknown &&
          V.Provenance != ConstantAddressProvenance::Scalar) {
        // Truncating an authenticated object address changes its identity.
        // Keep only the architectural-address role; the old container owner
        // must not be transferred to the wrapped numeric value.
        V.Provenance = ConstantAddressProvenance::Address;
        V.AddressOwnerVA = InvalidVA;
      }
      return V;
    }
    NdVar Converted = makeTemp(ArithmeticSize);
    if (V.Size < ArithmeticSize)
      emit(NdOp::INT_ZEXT, Converted, {V});
    else
      emit(NdOp::SUBBYTES, Converted, {V, NdVar::scalar(0, ArithmeticSize)});
    return Converted;
  };
  if (ArithmeticSize < 8 && !SegmentRelative &&
      MemOp.mem.base == X86_REG_INVALID && !HasIndex &&
      !RelocatedDisplacement && !HasAmbiguousI386GOTOFFDisplacement) {
    // An absolute displacement supplies the entire effective address, even
    // when its encoding is narrower than a process pointer. Wrap it first,
    // then publish the complete address at the normalized carrier width.
    // A narrow Address constant followed by ZEXT would instead claim that an
    // incomplete relocation fragment was being extended into a pointer.
    NdVar Absolute =
        AtAddressWidth(NdVar::address(uint64_t(MemOp.mem.disp), 8));
    Absolute.Size = 8;
    NdVar Complete = makeTemp(8);
    emit(NdOp::COPY, Complete, {Absolute});
    return Complete;
  }
  auto Acc = [&](NdVar V) {
    // An FS/GS memory operand consumes this number as an offset inside the
    // selected segment address space.  Even when its bits equal an image VA,
    // it is not an ordinary process address and must not be symbolized as one.
    if (SegmentRelative && V.isConst()) {
      V.Provenance = ConstantAddressProvenance::Scalar;
      V.AddressOwnerVA = InvalidVA;
    }
    V = AtAddressWidth(V);
    if (First) {
      emit(NdOp::COPY, EA, {V});
      First = false;
    } else {
      emit(NdOp::INT_ADD, EA, {EA, V});
    }
  };
  if (MemOp.mem.base != X86_REG_INVALID) {
    if (MemOp.mem.base == X86_REG_RIP) {
      if (RelocatedDisplacement && RelocatedDisplacementIsCompleteAddress) {
        Acc(*RelocatedDisplacement);
        ConsumedDisplacement = true;
      } else {
        Acc(NdVar::address(Addr + InsnSize, 8));
      }
    } else if (MemOp.mem.base == X86_REG_EIP) {
      // In 64-bit mode an address-size override makes EIP-relative arithmetic
      // wrap at 32 bits and then zero-extend. Fold the displacement at that
      // architectural width; adding it to the full instruction VA preserves a
      // stale high half.
      if (RelocatedDisplacement && RelocatedDisplacementIsCompleteAddress) {
        Acc(*RelocatedDisplacement);
      } else {
        const uint32_t NextEIP = static_cast<uint32_t>(Addr + InsnSize);
        const uint32_t Effective =
            NextEIP + static_cast<uint32_t>(MemOp.mem.disp);
        Acc(NdVar::address(Effective, 8));
      }
      ConsumedDisplacement = true;
    } else {
      auto RI = mapCapstoneReg(static_cast<x86_reg>(MemOp.mem.base));
      Acc(NdVar::reg(RI.Offset, RI.Size));
    }
  }
  if (HasIndex) {
    auto RI = mapCapstoneReg(static_cast<x86_reg>(MemOp.mem.index));
    NdVar Idx = AtAddressWidth(NdVar::reg(RI.Offset, RI.Size));
    if (MemOp.mem.scale > 1) {
      NdVar Scaled = makeTemp(ArithmeticSize);
      emit(NdOp::INT_MULT, Scaled,
           {Idx, NdVar::scalar(MemOp.mem.scale, ArithmeticSize)});
      Acc(Scaled);
    } else {
      Acc(Idx);
    }
  }
  if ((MemOp.mem.disp != 0 || RelocatedDisplacement ||
       HasAmbiguousI386GOTOFFDisplacement) &&
      !ConsumedDisplacement) {
    const bool IsCompleteAbsoluteAddress =
        !SegmentRelative && MemOp.mem.base == X86_REG_INVALID && !HasIndex;
    NdVar Displacement =
        RelocatedDisplacement ? *RelocatedDisplacement
        : IsCompleteAbsoluteAddress
            ? NdVar::address(static_cast<uint64_t>(MemOp.mem.disp),
                             ArithmeticSize)
            : NdVar::scalar(static_cast<uint64_t>(MemOp.mem.disp),
                            ArithmeticSize);
    const size_t DisplacementOpStart = Ops.size();
    Acc(Displacement);
    if (HasAmbiguousI386GOTOFFDisplacement &&
        static_cast<uint32_t>(MemOp.mem.disp) ==
            static_cast<uint32_t>(AmbiguousI386GOTOFFEncodedValue)) {
      const LowOp *ExactAdd = Ops.size() == DisplacementOpStart + 1
                                  ? &Ops[DisplacementOpStart]
                                  : nullptr;
      uint8_t ExactInput = 0;
      unsigned MatchingInputs = 0;
      if (ExactAdd && ExactAdd->Addr == Addr &&
          ExactAdd->Opcode == NdOp::INT_ADD) {
        for (uint8_t Input = 0; Input < ExactAdd->NumInputs; ++Input)
          if (ExactAdd->Inputs[Input].isConst() &&
              ExactAdd->Inputs[Input].Size == AmbiguousI386GOTOFFWidth &&
              ExactAdd->Inputs[Input].Provenance ==
                  ConstantAddressProvenance::Scalar &&
              static_cast<uint32_t>(ExactAdd->Inputs[Input].Offset) ==
                  static_cast<uint32_t>(AmbiguousI386GOTOFFEncodedValue)) {
            ++MatchingInputs;
            ExactInput = Input;
          }
      }
      if (!ExactAdd || MatchingInputs != 1 || AmbiguousI386GOTOFFOccurrence) {
        ConflictingAmbiguousI386GOTOFFUses = true;
        AmbiguousI386GOTOFFOccurrence.reset();
      } else {
        AmbiguousI386GOTOFFOccurrence = {
            AmbiguousI386GOTOFFFieldVA,
            Addr,
            ExactAdd->Seq,
            AmbiguousI386GOTOFFWidth,
            ExactInput,
            AmbiguousI386GOTOFFEncodedValue,
            RelocatedInstructionScalarOperandOccurrence::OperandKind::
                I386ELFAmbiguousGOTOFF,
            ExactAdd->Opcode,
            ExactAdd->Output};
      }
    }
  }
  if (First)
    Acc(SegmentRelative ? NdVar::scalar(0, ArithmeticSize)
                        : NdVar::address(0, ArithmeticSize));
  if (ArithmeticSize == 8)
    return EA;
  NdVar ExtendedEA = makeTemp(8);
  emit(NdOp::INT_ZEXT, ExtendedEA, {EA});
  return ExtendedEA;
}

NdMemoryAddressSpace
X86Lifter::LiftState::memoryAddressSpace(const cs_x86_op &MemOp) {
  switch (MemOp.mem.segment) {
  case X86_REG_FS:
    return NdMemoryAddressSpace::X86FS;
  case X86_REG_GS:
    return NdMemoryAddressSpace::X86GS;
  default:
    return NdMemoryAddressSpace::Default;
  }
}

void X86Lifter::LiftState::storeToMem(const cs_x86_op &MemOp, NdVar Val) {
  NdVar EA = computeEA(MemOp);
  emit(NdOp::STORE, {}, {EA, Val}, NdMemoryOrdering::None,
       memoryAddressSpace(MemOp));
}

NdVar X86Lifter::LiftState::emitByteSwap(NdVar Src) {
  uint16_t Sz = Src.Size;
  NdVar Result = makeTemp(Sz);
  if (Sz == 2) {
    NdVar Lo = makeTemp(2);
    NdVar Hi = makeTemp(2);
    emit(NdOp::INT_AND, Lo, {Src, NdVar::scalar(0xFF, 2)});
    emit(NdOp::INT_LEFT, Lo, {Lo, NdVar::scalar(8, 2)});
    emit(NdOp::INT_RIGHT, Hi, {Src, NdVar::scalar(8, 2)});
    emit(NdOp::INT_OR, Result, {Lo, Hi});
  } else if (Sz == 4) {
    NdVar B0 = makeTemp(4), B1 = makeTemp(4);
    NdVar B2 = makeTemp(4), B3 = makeTemp(4);
    NdVar T0 = makeTemp(4), T1 = makeTemp(4);
    NdVar T2 = makeTemp(4), T3 = makeTemp(4);
    emit(NdOp::INT_AND, B0, {Src, NdVar::scalar(0xFF, 4)});
    emit(NdOp::INT_LEFT, T0, {B0, NdVar::scalar(24, 4)});
    emit(NdOp::INT_AND, B1, {Src, NdVar::scalar(0xFF00, 4)});
    emit(NdOp::INT_LEFT, T1, {B1, NdVar::scalar(8, 4)});
    emit(NdOp::INT_RIGHT, T2, {Src, NdVar::scalar(8, 4)});
    emit(NdOp::INT_AND, B2, {T2, NdVar::scalar(0xFF00, 4)});
    emit(NdOp::INT_RIGHT, T3, {Src, NdVar::scalar(24, 4)});
    emit(NdOp::INT_AND, B3, {T3, NdVar::scalar(0xFF, 4)});
    NdVar R01 = makeTemp(4), R23 = makeTemp(4);
    emit(NdOp::INT_OR, R01, {T0, T1});
    emit(NdOp::INT_OR, R23, {B2, B3});
    emit(NdOp::INT_OR, Result, {R01, R23});
  } else if (Sz == 8) {
    NdVar B0 = makeTemp(8), B1 = makeTemp(8);
    NdVar B2 = makeTemp(8), B3 = makeTemp(8);
    NdVar B4 = makeTemp(8), B5 = makeTemp(8);
    NdVar B6 = makeTemp(8), B7 = makeTemp(8);
    NdVar T0 = makeTemp(8), T1 = makeTemp(8);
    NdVar T2 = makeTemp(8), T3 = makeTemp(8);
    NdVar T4 = makeTemp(8), T5 = makeTemp(8);
    NdVar T6 = makeTemp(8), T7 = makeTemp(8);
    emit(NdOp::INT_AND, B0, {Src, NdVar::scalar(0xFF, 8)});
    emit(NdOp::INT_LEFT, T0, {B0, NdVar::scalar(56, 8)});
    emit(NdOp::INT_AND, B1, {Src, NdVar::scalar(0xFF00, 8)});
    emit(NdOp::INT_LEFT, T1, {B1, NdVar::scalar(40, 8)});
    emit(NdOp::INT_AND, B2, {Src, NdVar::scalar(0xFF0000, 8)});
    emit(NdOp::INT_LEFT, T2, {B2, NdVar::scalar(24, 8)});
    emit(NdOp::INT_AND, B3, {Src, NdVar::scalar(0xFF000000ULL, 8)});
    emit(NdOp::INT_LEFT, T3, {B3, NdVar::scalar(8, 8)});
    emit(NdOp::INT_RIGHT, T4, {Src, NdVar::scalar(8, 8)});
    emit(NdOp::INT_AND, B4, {T4, NdVar::scalar(0xFF000000ULL, 8)});
    emit(NdOp::INT_RIGHT, T5, {Src, NdVar::scalar(24, 8)});
    emit(NdOp::INT_AND, B5, {T5, NdVar::scalar(0xFF0000, 8)});
    emit(NdOp::INT_RIGHT, T6, {Src, NdVar::scalar(40, 8)});
    emit(NdOp::INT_AND, B6, {T6, NdVar::scalar(0xFF00, 8)});
    emit(NdOp::INT_RIGHT, T7, {Src, NdVar::scalar(56, 8)});
    emit(NdOp::INT_AND, B7, {T7, NdVar::scalar(0xFF, 8)});
    NdVar R01 = makeTemp(8), R23 = makeTemp(8);
    NdVar R45 = makeTemp(8), R67 = makeTemp(8);
    NdVar R03 = makeTemp(8), R47 = makeTemp(8);
    emit(NdOp::INT_OR, R01, {T0, T1});
    emit(NdOp::INT_OR, R23, {T2, T3});
    emit(NdOp::INT_OR, R45, {B4, B5});
    emit(NdOp::INT_OR, R67, {B6, B7});
    emit(NdOp::INT_OR, R03, {R01, R23});
    emit(NdOp::INT_OR, R47, {R45, R67});
    emit(NdOp::INT_OR, Result, {R03, R47});
  } else {
    emit(NdOp::COPY, Result, {Src});
  }
  return Result;
}

// ===----------------------------------------------------------------------===//
// Operand read / write
// ===----------------------------------------------------------------------===//

NdVar X86Lifter::operandRead(LiftState &S, const cs_x86_op &Op) {
  uint16_t Sz = static_cast<uint16_t>(Op.size);
  switch (Op.type) {
  case X86_OP_REG: {
    auto RI = mapCapstoneReg(static_cast<x86_reg>(Op.reg));
    if (Op.reg >= X86_REG_K0 && Op.reg <= X86_REG_K7 &&
        (Op.size == 1 || Op.size == 2 || Op.size == 4 || Op.size == 8))
      RI.Size = static_cast<uint16_t>(Op.size);
    return NdVar::reg(RI.Offset, RI.Size);
  }
  case X86_OP_IMM:
    if (S.RelocatedImmediate) {
      NdVar Value = *S.RelocatedImmediate;
      Value.Size = Sz;
      return Value;
    }
    // An encoded immediate is role-neutral until the instruction handler or
    // an exact relocation occurrence establishes its semantics. In
    // particular, MOVABS may legitimately carry a function address.
    return NdVar::cst(static_cast<uint64_t>(Op.imm), Sz);
  case X86_OP_MEM: {
    NdVar EA = S.computeEA(Op);
    NdVar Result = S.makeTemp(Sz);
    S.emit(NdOp::LOAD, Result, {EA}, NdMemoryOrdering::None,
           LiftState::memoryAddressSpace(Op));
    return Result;
  }
  default:
    return NdVar::scalar(0, Sz);
  }
}

NdVar X86Lifter::operandWrite(const cs_x86_op &Op) {
  uint16_t Sz = static_cast<uint16_t>(Op.size);
  switch (Op.type) {
  case X86_OP_REG: {
    auto RI = mapCapstoneReg(static_cast<x86_reg>(Op.reg));
    if (Op.reg >= X86_REG_K0 && Op.reg <= X86_REG_K7 &&
        (Op.size == 1 || Op.size == 2 || Op.size == 4 || Op.size == 8))
      RI.Size = static_cast<uint16_t>(Op.size);
    return NdVar::reg(RI.Offset, RI.Size);
  }
  case X86_OP_MEM:
    return NdVar::ram(0, Sz);
  default:
    return NdVar::scalar(0, Sz);
  }
}

// ===----------------------------------------------------------------------===//
// Flag emission helpers
// ===----------------------------------------------------------------------===//

static bool isUnmappedRegister(const NdVar &Var) {
  return Var.isReg() && (Var.Offset == UINT64_C(0xffff) || Var.Size == 0);
}

// A probe never reads computed flag values. Keep the first operation
// and any flag calculation that could expose an unmapped register to
// the instruction's final validation.
template <typename... Inputs>
static bool canOmitFlags(const X86Lifter::LiftState &S,
                         const Inputs &...Values) {
  return S.ControlFlowOnly && S.OpsStart < S.Ops.size() &&
         (!isUnmappedRegister(Values) && ...);
}

void X86Lifter::emitPF(LiftState &S, NdVar Result) {
  NdVar LoByte = S.makeTemp(1);
  S.emit(NdOp::SUBBYTES, LoByte, {Result, NdVar::scalar(0, 4)});
  NdVar PopCnt = S.makeTemp(1);
  S.emit(NdOp::POPCOUNT, PopCnt, {LoByte});
  NdVar ParBit = S.makeTemp(1);
  S.emit(NdOp::INT_AND, ParBit, {PopCnt, NdVar::scalar(1, 1)});
  S.emit(NdOp::INT_EQUAL, NdVar::reg(x86reg::PF, 1),
         {ParBit, NdVar::scalar(0, 1)});
}

void X86Lifter::emitZSPF(LiftState &S, NdVar Result) {
  if (canOmitFlags(S, Result))
    return;
  S.emit(NdOp::INT_EQUAL, NdVar::reg(x86reg::ZF, 1),
         {Result, NdVar::scalar(0, Result.Size)});
  S.emit(NdOp::INT_SLESS, NdVar::reg(x86reg::SF, 1),
         {Result, NdVar::scalar(0, Result.Size)});
  emitPF(S, Result);
}

void X86Lifter::emitFlagsLogic(LiftState &S, NdVar Result) {
  if (canOmitFlags(S, Result))
    return;
  emitZSPF(S, Result);
  S.emit(NdOp::COPY, NdVar::reg(x86reg::CF, 1), {NdVar::scalar(0, 1)});
  S.emit(NdOp::COPY, NdVar::reg(x86reg::OF, 1), {NdVar::scalar(0, 1)});
  S.recordUndefinedBits(NdVar::reg(x86reg::AF, 1), 0, 1);
}

// AF (auxiliary carry) reflects a carry/borrow out of bit 3, identical for
// add and subtract: AF = bit 4 of (A ^ B ^ Result).  Previously unmodeled, so
// LAHF/PUSHF read a stale 0 for it.
void X86Lifter::emitAF(LiftState &S, NdVar Result, NdVar A, NdVar B) {
  if (canOmitFlags(S, Result, A, B))
    return;
  uint16_t Sz = Result.Size;
  NdVar AxB = S.makeTemp(Sz);
  S.emit(NdOp::INT_XOR, AxB, {A, B});
  NdVar AxBxR = S.makeTemp(Sz);
  S.emit(NdOp::INT_XOR, AxBxR, {AxB, Result});
  NdVar AfBit = S.makeTemp(Sz);
  S.emit(NdOp::INT_AND, AfBit, {AxBxR, NdVar::scalar(0x10, Sz)});
  S.emit(NdOp::INT_NOTEQUAL, NdVar::reg(x86reg::AF, 1),
         {AfBit, NdVar::scalar(0, Sz)});
}

void X86Lifter::emitFlagsArith(LiftState &S, NdVar Result, NdVar A, NdVar B,
                               bool IsSub) {
  if (canOmitFlags(S, Result, A, B))
    return;
  emitZSPF(S, Result);
  emitAF(S, Result, A, B);
  if (IsSub) {
    S.emit(NdOp::INT_LESS, NdVar::reg(x86reg::CF, 1), {A, B});
    S.emit(NdOp::INT_SBOR, NdVar::reg(x86reg::OF, 1), {A, B});
  } else {
    S.emit(NdOp::INT_CARRY, NdVar::reg(x86reg::CF, 1), {A, B});
    S.emit(NdOp::INT_SOVF, NdVar::reg(x86reg::OF, 1), {A, B});
  }
}

NdVar X86Lifter::extractBit(LiftState &S, NdVar Val, unsigned BitPos) {
  uint16_t Sz = Val.Size;
  NdVar Shifted = S.makeTemp(Sz);
  S.emit(NdOp::INT_RIGHT, Shifted, {Val, NdVar::scalar(BitPos, Sz)});
  NdVar Bit = S.makeTemp(1);
  S.emit(NdOp::SUBBYTES, Bit, {Shifted, NdVar::scalar(0, 4)});
  S.emit(NdOp::INT_AND, Bit, {Bit, NdVar::scalar(1, 1)});
  return Bit;
}

void X86Lifter::emitShiftRotateOF(LiftState &S, NdVar Cnt, NdVar OfBit) {
  // Only a one-bit shift or rotate defines OF; a constant count decides here.
  if (Cnt.isConst()) {
    if (Cnt.Offset == 1)
      S.emit(NdOp::COPY, NdVar::reg(x86reg::OF, 1), {OfBit});
    return;
  }
  NdVar IsOne = S.makeTemp(1);
  S.emit(NdOp::INT_EQUAL, IsOne, {Cnt, NdVar::scalar(1, Cnt.Size)});
  NdVar NewOF = S.makeTemp(1);
  S.emit(NdOp::SELECT, NewOF, {IsOne, OfBit, NdVar::reg(x86reg::OF, 1)});
  S.emit(NdOp::COPY, NdVar::reg(x86reg::OF, 1), {NewOF});
}

void X86Lifter::emitZeroCountFlagGuard(
    LiftState &S, NdVar Cnt,
    std::initializer_list<std::pair<int, NdVar>> Flags) {
  // A zero count restores every flag and any other count keeps the new ones;
  // a constant count decides here.
  if (Cnt.isConst()) {
    if (Cnt.Offset == 0)
      for (const auto &F : Flags)
        S.emit(NdOp::COPY, NdVar::reg(F.first, 1), {F.second});
    return;
  }
  NdVar IsZero = S.makeTemp(1);
  S.emit(NdOp::INT_EQUAL, IsZero, {Cnt, NdVar::scalar(0, Cnt.Size)});
  for (const auto &F : Flags) {
    NdVar Cur = S.makeTemp(1);
    S.emit(NdOp::COPY, Cur, {NdVar::reg(F.first, 1)});
    NdVar Restored = S.makeTemp(1);
    S.emit(NdOp::SELECT, Restored, {IsZero, F.second, Cur});
    S.emit(NdOp::COPY, NdVar::reg(F.first, 1), {Restored});
  }
}

// ===----------------------------------------------------------------------===//
// Main dispatch
// ===----------------------------------------------------------------------===//

namespace {

bool isLegacyEncodingPrefix(uint8_t Byte, bool Is64Bit) {
  switch (Byte) {
  case 0xF0:
  case 0xF2:
  case 0xF3:
  case 0x2E:
  case 0x36:
  case 0x3E:
  case 0x26:
  case 0x64:
  case 0x65:
  case 0x66:
  case 0x67:
    return true;
  default:
    return Is64Bit && Byte >= 0x40 && Byte <= 0x4F;
  }
}

// HLE belongs to the memory operation. Capstone can retain LOCK in prefix[0]
// while dropping F2/F3 there, so inspect the original prefixes before any
// ordinary atomic/move lowering can erase the transactional boundary.
bool hasHardwareLockElisionPrefix(const cs_insn *Insn, bool Is64Bit) {
  if (Insn->size > x86::kMaxInstructionLen)
    return false;
  bool Locked = false;
  uint8_t Repeat = 0;
  size_t Offset = 0;
  while (Offset < Insn->size &&
         isLegacyEncodingPrefix(Insn->bytes[Offset], Is64Bit)) {
    const uint8_t Prefix = Insn->bytes[Offset++];
    Locked |= Prefix == 0xf0;
    if (Prefix == 0xf2 || Prefix == 0xf3)
      Repeat = Prefix;
  }
  if (!Repeat || Offset == Insn->size)
    return false;
  if (Locked)
    return true;
  // XCHG is implicitly locked. XRELEASE also permits the ModRM
  // register/immediate MOV stores; a MOV load or XACQUIRE MOV is not HLE.
  if (Is64Bit && Insn->bytes[Offset] == 0xd5) {
    if (Offset + 2 >= Insn->size || (Insn->bytes[Offset + 1] & 0x80) != 0)
      return false;
    Offset += 2;
  }
  if (Offset + 1 >= Insn->size || (Insn->bytes[Offset + 1] & 0xc0) == 0xc0)
    return false;
  const uint8_t Opcode = Insn->bytes[Offset];
  return Opcode == 0x86 || Opcode == 0x87 ||
         (Repeat == 0xf3 && (Opcode == 0x88 || Opcode == 0x89 ||
                             Opcode == 0xc6 || Opcode == 0xc7));
}

// VEX.128 and EVEX.128 register destinations clear every modeled vector bit
// above bit 127. Capstone exposes the decoded operands but not the encoded
// vector length, so read L/LL directly from the prefix bytes. Legacy prefixes
// are skipped to keep address-size and segment overrides from changing this
// encoding decision.
bool hasVexOrEvexEncoding(const cs_insn *Insn, bool Is64Bit) {
  size_t I = 0;
  while (I < Insn->size && isLegacyEncodingPrefix(Insn->bytes[I], Is64Bit))
    ++I;
  if (I >= Insn->size)
    return false;

  return (Insn->bytes[I] == 0xC5 && I + 1 < Insn->size) ||
         (Insn->bytes[I] == 0xC4 && I + 2 < Insn->size) ||
         (Insn->bytes[I] == 0x62 && I + 3 < Insn->size);
}

// APX promotes legacy instructions to EVEX map 4.  With EVEX.ND set, such an
// instruction writes its destination register in full, as a new data
// destination and as the zero-upper destination of SETcc and IMUL alike: an
// 8- or 16-bit result also clears bits 63:OSIZE.
bool writesWholeApxDestination(const cs_insn *Insn) {
  size_t I = 0;
  while (I < Insn->size && isLegacyEncodingPrefix(Insn->bytes[I], true))
    ++I;
  if (I + x86::kEvexP2Offset >= Insn->size ||
      Insn->bytes[I] != x86::kEvexEscape)
    return false;
  const uint8_t P0 = Insn->bytes[I + x86::kEvexP0Offset];
  const uint8_t P2 = Insn->bytes[I + x86::kEvexP2Offset];
  return (P0 & x86::kEvexMapMask) == x86::kEvexMapPromotedLegacy &&
         (P2 & x86::kEvexNewDataDestination) != 0;
}

// Shared strict legacy scalar form admission. Keep this form version closed:
// extending a form requires separate undefined-output and opaque-bank audits.
// Neither claim follows from absent LowIR writes or Capstone register masks.
bool hasAuditedLegacyIntegerForm(const cs_insn *Insn, Arch TargetArch) {
  const cs_x86 &X86 = Insn->detail->x86;
  const bool Is64Bit = TargetArch == Arch::X64;
  if (Insn->size == 0 || Insn->size > 15 ||
      X86.op_count > sizeof(X86.operands) / sizeof(X86.operands[0]) ||
      (Is64Bit ? X86.addr_size != 4 && X86.addr_size != 8
               : X86.addr_size != 2 && X86.addr_size != 4))
    return false;
  size_t OpcodeOffset = 0;
  bool Bnd = false;
  while (OpcodeOffset < Insn->size &&
         isLegacyEncodingPrefix(Insn->bytes[OpcodeOffset], Is64Bit)) {
    const uint8_t Prefix = Insn->bytes[OpcodeOffset++];
    if (Prefix == 0xf0 || Prefix == 0xf3 || (Prefix == 0xf2 && Bnd))
      return false;
    Bnd |= Prefix == 0xf2;
  }
  if (OpcodeOffset == Insn->size || hasVexOrEvexEncoding(Insn, Is64Bit) ||
      (Is64Bit && Insn->bytes[OpcodeOffset] == 0xd5))
    return false;

  if (Bnd) {
    // F2 on these original transfers preserves bounds; it adds no arbitrary
    // output. Do not admit F2 arithmetic, HLE memory or repeated prefixes.
    if (x86MpxBranchEffect({Insn->bytes, Insn->size}, TargetArch) !=
        X86MpxBranch::Preserve)
      return false;
    switch (Insn->id) {
    case X86_INS_CALL:
    case X86_INS_RET:
    case X86_INS_JMP:
#define NEVERD_X86_CONDITION(Suffix, Code) case X86_INS_J##Suffix:
#include "X86ConditionCodes.def"
      break;
    default:
      return false;
    }
  }

  const uint64_t GeneralRegisterEnd = Is64Bit ? x86reg::RIP : x86reg::R8;
  auto GeneralRegister = [&](x86_reg Reg, unsigned Size) {
    const RegInfo Register = mapCapstoneReg(Reg);
    return Register.Size == Size && Register.Offset < GeneralRegisterEnd &&
           Register.Offset % 8 + Size <= 8;
  };
  auto MemoryOperand = [&](const cs_x86_op &Operand) {
    const auto &Memory = Operand.mem;
    switch (Memory.segment) {
    case X86_REG_INVALID:
    case X86_REG_CS:
    case X86_REG_DS:
    case X86_REG_ES:
    case X86_REG_FS:
    case X86_REG_GS:
    case X86_REG_SS:
      break;
    default:
      return false;
    }
    if (Memory.scale != 1 && Memory.scale != 2 && Memory.scale != 4 &&
        Memory.scale != 8)
      return false;
    // Redundant SIB scale bits contribute nothing without an index. Decoders
    // may retain them with INVALID or with the width-specific EIZ/RIZ alias.
    if (X86.addr_size == 2) {
      if (Memory.scale != 1)
        return false;
      if (Memory.index != X86_REG_INVALID)
        return (Memory.base == X86_REG_BX || Memory.base == X86_REG_BP) &&
               (Memory.index == X86_REG_SI || Memory.index == X86_REG_DI);
      return Memory.base == X86_REG_INVALID || Memory.base == X86_REG_BX ||
             Memory.base == X86_REG_BP || Memory.base == X86_REG_SI ||
             Memory.base == X86_REG_DI;
    }
    const x86_reg IP = X86.addr_size == 8 ? X86_REG_RIP : X86_REG_EIP;
    if (Memory.base == IP)
      return Is64Bit && Memory.index == X86_REG_INVALID;
    if (Memory.base != X86_REG_INVALID &&
        !GeneralRegister(Memory.base, X86.addr_size))
      return false;
    return isNoSibIndex(Memory.index, X86.addr_size) ||
           (Memory.index != X86_REG_ESP && Memory.index != X86_REG_RSP &&
            GeneralRegister(Memory.index, X86.addr_size));
  };
  auto ScalarOperand = [&](const cs_x86_op &Operand) {
    const unsigned Size = Operand.size;
    if ((Size != 1 && Size != 2 && Size != 4 && Size != 8) ||
        (!Is64Bit && Size == 8))
      return false;
    if (Operand.type == X86_OP_IMM)
      return true;
    if (Operand.type == X86_OP_MEM)
      return MemoryOperand(Operand);
    if (Operand.type != X86_OP_REG)
      return false;
    // Include AH..BH aliases, but no system, vector, flags or APX registers.
    return GeneralRegister(static_cast<x86_reg>(Operand.reg), Size);
  };
  for (unsigned I = 0; I < X86.op_count; ++I)
    if (!ScalarOperand(X86.operands[I]))
      return false;
  auto Writable = [](const cs_x86_op &Operand) {
    return Operand.type == X86_OP_REG || Operand.type == X86_OP_MEM;
  };
  auto Binary = [&] {
    return X86.op_count == 2 && Writable(X86.operands[0]) &&
           X86.operands[0].size == X86.operands[1].size &&
           !(X86.operands[0].type == X86_OP_MEM &&
             X86.operands[1].type == X86_OP_MEM);
  };
  if (shiftundefined::isSingleShift(Insn->id) ||
      shiftundefined::isRotate(Insn->id))
    return shiftundefined::form(Insn, TargetArch);
  if (bitundefined::isBitTest(Insn->id))
    return bitundefined::form(Insn, TargetArch);
  if (Insn->id == X86_INS_XADD)
    return xaddaudit::form(Insn, TargetArch);
  if (doubleshiftundefined::isDoubleShift(Insn->id))
    return doubleshiftundefined::form(Insn, TargetArch);
  switch (Insn->id) {
  // Arithmetic defines all six arithmetic flags; logic defines five and
  // records AF below. DF is preserved.
  case X86_INS_ADD:
  case X86_INS_ADC:
  case X86_INS_SUB:
  case X86_INS_SBB:
  case X86_INS_CMP:
  case X86_INS_AND:
  case X86_INS_OR:
  case X86_INS_XOR:
  case X86_INS_TEST:
  case X86_INS_MOV:
  case X86_INS_MOVABS:
    return Binary();
  case X86_INS_MOVZX:
  case X86_INS_MOVSX:
    if (X86.op_count != 2 || X86.operands[0].type != X86_OP_REG ||
        !Writable(X86.operands[1]))
      return false;
    // Equal-width 16-bit forms decode, but remain outside this initial audit.
    return X86.operands[1].size <= 2 &&
           X86.operands[0].size > X86.operands[1].size;
  case X86_INS_MOVSXD:
    return Is64Bit && X86.op_count == 2 && X86.operands[0].type == X86_OP_REG &&
           Writable(X86.operands[1]) && X86.operands[1].size == 4 &&
           (X86.operands[0].size == 4 || X86.operands[0].size == 8);
  case X86_INS_LEA:
    return X86.op_count == 2 && X86.operands[0].type == X86_OP_REG &&
           X86.operands[0].size >= 2 && X86.operands[1].type == X86_OP_MEM;
  case X86_INS_XCHG:
    return Binary() && Writable(X86.operands[1]);
  // INC/DEC preserve CF; NEG defines it; NOT/BSWAP preserve every flag.
  case X86_INS_INC:
  case X86_INS_DEC:
  case X86_INS_NEG:
  case X86_INS_NOT:
    return X86.op_count == 1 && Writable(X86.operands[0]);
  case X86_INS_BSWAP:
    return X86.op_count == 1 && X86.operands[0].type == X86_OP_REG &&
           X86.operands[0].size >= 4;
  case X86_INS_PUSH:
  case X86_INS_POP:
    return X86.op_count == 1 &&
           (X86.operands[0].size == 2 ||
            X86.operands[0].size == (Is64Bit ? 8 : 4)) &&
           (Insn->id == X86_INS_PUSH || Writable(X86.operands[0]));
  case X86_INS_CALL:
  case X86_INS_JMP:
    return X86.op_count == 1 && (X86.operands[0].type == X86_OP_IMM ||
                                 X86.operands[0].size == (Is64Bit ? 8 : 4) ||
                                 (!Is64Bit && X86.operands[0].size == 2));
#define NEVERD_X86_CONDITION(Suffix, Code) case X86_INS_J##Suffix:
#include "X86ConditionCodes.def"
  case X86_INS_JCXZ:
  case X86_INS_JECXZ:
  case X86_INS_JRCXZ:
    return X86.op_count == 1 && X86.operands[0].type == X86_OP_IMM;
  case X86_INS_LOOP:
  case X86_INS_LOOPE:
  case X86_INS_LOOPNE:
    // LOOP/LOOPcc decrement the address-sized counter and preserve all flags.
    // No undefined output on completion. Legacy operand-sized target
    // truncation has a separate execution owner; this audit is long-mode only.
    return Is64Bit && X86.op_count == 1 && X86.operands[0].type == X86_OP_IMM &&
           Insn->size == OpcodeOffset + 2 &&
           Insn->bytes[OpcodeOffset] == (Insn->id == X86_INS_LOOP    ? 0xe2
                                         : Insn->id == X86_INS_LOOPE ? 0xe1
                                                                     : 0xe0);
#define NEVERD_X86_CONDITION(Suffix, Code) case X86_INS_SET##Suffix:
#include "X86ConditionCodes.def"
    return X86.op_count == 1 && Writable(X86.operands[0]) &&
           X86.operands[0].size == 1;
#define NEVERD_X86_CONDITION(Suffix, Code) case X86_INS_CMOV##Suffix:
#include "X86ConditionCodes.def"
    return Binary() && X86.operands[0].type == X86_OP_REG &&
           Writable(X86.operands[1]) && X86.operands[0].size >= 2;
  case X86_INS_RET:
    return X86.op_count == 0 ||
           (X86.op_count == 1 && X86.operands[0].type == X86_OP_IMM);
  case X86_INS_NOP:
    return X86.op_count <= 1;
  case X86_INS_CBW:
  case X86_INS_CWDE:
  case X86_INS_CDQE:
  case X86_INS_CWD:
  case X86_INS_CDQ:
  case X86_INS_CQO:
  case X86_INS_CLC:
  case X86_INS_STC:
  case X86_INS_CLI:
  case X86_INS_STI:
  case X86_INS_CMC:
  case X86_INS_CLD:
  case X86_INS_STD:
  case X86_INS_LAHF:
  case X86_INS_SAHF:
  case X86_INS_PUSHF:
  case X86_INS_PUSHFD:
  case X86_INS_PUSHFQ:
  case X86_INS_POPF:
  case X86_INS_POPFD:
  case X86_INS_POPFQ:
    return X86.op_count == 0;
  default:
    return false;
  }
}

} // namespace

void X86Lifter::lift(const cs_insn *Insn, std::vector<LowOp> &Ops,
                     llvm::ArrayRef<RelocatedAddressOperand> Relocs,
                     llvm::ArrayRef<RelocatedScalarOperand> ScalarRelocs,
                     LowInstructionUndefinedEffects *UndefinedEffects,
                     LowInstructionPreservedState *PreservedState,
                     X86UD0FetchTail UD0Tail) {
  liftImpl(Insn, Ops, Relocs, ScalarRelocs, LiftMode::Full, UndefinedEffects,
           PreservedState, nullptr, UD0Tail);
}

void X86Lifter::liftForControlFlow(const cs_insn *Insn, std::vector<LowOp> &Ops,
                                   X86UD0FetchTail UD0Tail) {
  liftImpl(Insn, Ops, {}, {}, LiftMode::ControlFlow, nullptr, nullptr, nullptr,
           UD0Tail);
}

void X86Lifter::liftWithUndefinedTransfer(
    const cs_insn *Insn, std::vector<LowOp> &Ops,
    llvm::ArrayRef<RelocatedAddressOperand> Relocs,
    llvm::ArrayRef<RelocatedScalarOperand> ScalarRelocs,
    LowUndefinedTransfer &Transfer, X86UD0FetchTail UD0Tail) {
  liftImpl(Insn, Ops, Relocs, ScalarRelocs, LiftMode::Full, nullptr, nullptr,
           &Transfer, UD0Tail);
}

namespace {

bool isX64MemoryNearTransfer(const cs_insn *Insn, unsigned Id,
                             uint8_t ModRMOperation) {
  if (!Insn || !Insn->detail || Insn->id != Id || Insn->size > 15)
    return false;
  const cs_x86 &X86 = Insn->detail->x86;
  // Capstone can erase ignored prefixes from its normalized detail. Admit an
  // exact raw grammar rather than inferring their absence from prefix[].
  size_t Offset = 0;
  const bool Address32 = Offset < Insn->size && Insn->bytes[Offset] == 0x67;
  if (Address32)
    ++Offset;
  uint8_t Rex = 0;
  if (Offset < Insn->size && (Insn->bytes[Offset] & 0xf0) == 0x40)
    Rex = Insn->bytes[Offset++];
  if (Offset + 2 > Insn->size || Insn->bytes[Offset] != 0xff)
    return false;
  const uint8_t ModRM = Insn->bytes[Offset + 1];
  return (ModRM & 0x38) == ModRMOperation && (ModRM & 0xc0) != 0xc0 &&
         X86.encoding.modrm_offset == Offset + 1 && X86.modrm == ModRM &&
         X86.rex == Rex && X86.op_count == 1 &&
         X86.operands[0].type == X86_OP_MEM && X86.operands[0].size == 8 &&
         X86.operands[0].mem.segment == X86_REG_INVALID &&
         X86.addr_size == (Address32 ? 4 : 8);
}

} // namespace

bool X86Lifter::liftX64MemoryCall(
    const cs_insn *Insn, std::vector<LowOp> &Ops,
    LowInstructionUndefinedEffects *UndefinedEffects,
    LowInstructionPreservedState *PreservedState) {
  if (PreservedState)
    *PreservedState = {};
  if (UndefinedEffects) {
    *UndefinedEffects = {};
    UndefinedEffects->Diagnostic =
        "instruction has no audited x64 memory-call projection";
  }
  if (TargetArch != Arch::X64 ||
      !isX64MemoryNearTransfer(Insn, X86_INS_CALL, 0x10))
    return false;
  liftImpl(Insn, Ops, {}, {}, LiftMode::MemoryControlTarget, UndefinedEffects,
           PreservedState);
  return true;
}

bool X86Lifter::liftX64MemoryJump(
    const cs_insn *Insn, std::vector<LowOp> &Ops,
    LowInstructionUndefinedEffects *UndefinedEffects,
    LowInstructionPreservedState *PreservedState) {
  if (PreservedState)
    *PreservedState = {};
  if (UndefinedEffects) {
    *UndefinedEffects = {};
    UndefinedEffects->Diagnostic =
        "instruction has no audited x64 memory-jump projection";
  }
  if (TargetArch != Arch::X64 ||
      !isX64MemoryNearTransfer(Insn, X86_INS_JMP, 0x20))
    return false;
  liftImpl(Insn, Ops, {}, {}, LiftMode::MemoryControlTarget, UndefinedEffects,
           PreservedState);
  return true;
}

void X86Lifter::liftImpl(const cs_insn *Insn, std::vector<LowOp> &Ops,
                         llvm::ArrayRef<RelocatedAddressOperand> Relocs,
                         llvm::ArrayRef<RelocatedScalarOperand> ScalarRelocs,
                         LiftMode Mode,
                         LowInstructionUndefinedEffects *UndefinedEffects,
                         LowInstructionPreservedState *PreservedState,
                         LowUndefinedTransfer *Transfer,
                         X86UD0FetchTail UD0Tail) {
  if (Transfer)
    *Transfer = {};
  if (PreservedState)
    *PreservedState = {};
  if (UndefinedEffects) {
    *UndefinedEffects = {};
    UndefinedEffects->Diagnostic = "instruction lift did not complete";
  }
  LastGetPcOccurrence.reset();
  LastScalarOperandOccurrence.reset();
  auto *Detail = Insn ? Insn->detail : nullptr;
  if (!Detail)
    throw UnliftedInstruction(Insn ? Insn->address : InvalidVA,
                              "missing x86 instruction detail", nullptr);

  if (!(TargetArch == Arch::X64 && Insn->id == X86_INS_UD0) &&
      hasHardwareLockElisionPrefix(Insn, TargetArch == Arch::X64))
    throw UnliftedInstruction(Insn->address, Insn->mnemonic, Insn->op_str);

  auto &X86 = Detail->x86;
  // Capstone can label FF /3 and /5 as CALL/JMP rather than LCALL/LJMP.
  // Their selector-bearing memory operands still require a far-transfer owner.
  if (!isLinuxKernel() && X86.opcode[0] == 0xff &&
      ((X86.modrm & 0x38) == 0x18 || (X86.modrm & 0x38) == 0x28))
    throw UnliftedInstruction(Insn->address, Insn->mnemonic, Insn->op_str);

  // These instructions leave the ordinary call/return domain and have no
  // faithful ordinary-C projection yet. Refuse before publishing any
  // operations, including when permissive lifting was asked for: a NOP or
  // generic SYSCALL loses the architectural continuation.  The architectural
  // returns are the exception: far and interrupt returns (liftControl) and the
  // syscall returns SYSRET/SYSRETQ and SYSEXIT/SYSEXITQ (liftExt /
  // liftLegacyExt) lift to explicit terminal state-transfer intrinsics that
  // name their frame/register inputs. SYSENTER has an opaque terminal effect;
  // only an explicit MSR environment can reconstruct its continuation. RSM
  // still requires the complete SMRAM save state. XBEGIN keeps its abort
  // continuation as a second exit of its own instruction (liftTransactions).
  switch (Insn->id) {
  case X86_INS_RSM:
  case X86_INS_UIRET:
  case X86_INS_ERETS:
  case X86_INS_ERETU:
    throw UnliftedInstruction(Insn->address, Insn->mnemonic, Insn->op_str);
  case X86_INS_LCALL:
  case X86_INS_LJMP:
    // Only the native kernel environment owns the bounded far transfers
    // admitted in liftControl. Do not infer a flat user-mode descriptor.
    if (!isLinuxKernel())
      throw UnliftedInstruction(Insn->address, Insn->mnemonic, Insn->op_str);
    break;
  default:
    break;
  }

  LiftState S(Insn->address, static_cast<uint16_t>(Insn->size), Ops);
  S.UD0Tail = UD0Tail;
  // Each decoded instruction is one publication transaction. A refused
  // handler may already have computed an address or emitted a partial result.
  llvm::scope_exit Rollback([&] { Ops.resize(S.OpsStart); });
  LowInstructionUndefinedEffects EffectsDraft;
  S.UndefinedEffects = (UndefinedEffects || Transfer) ? &EffectsDraft : nullptr;
  S.LoadMemoryControlTarget = Mode == LiftMode::MemoryControlTarget;
  S.ControlFlowOnly = Mode == LiftMode::ControlFlow;
  S.AddressSize = X86.addr_size != 0
                      ? static_cast<uint16_t>(X86.addr_size)
                      : static_cast<uint16_t>(TargetArch == Arch::X64 ? 8 : 4);
  bool ConflictingDisplacementOwners = false;
  bool ConflictingImmediateOwners = false;
  const cs_x86_op *ImmediateOperand = nullptr;
  if (!Relocs.empty() || !ScalarRelocs.empty())
    for (uint8_t I = 0; I < X86.op_count; ++I)
      if (X86.operands[I].type == X86_OP_IMM) {
        ImmediateOperand = &X86.operands[I];
        break;
      }
  for (const RelocatedAddressOperand &Reloc : Relocs) {
    if (Reloc.Width == 0)
      continue;
    const unsigned Bits = Reloc.Width * 8;
    const uint64_t Mask = Bits >= 64 ? std::numeric_limits<uint64_t>::max()
                                     : (uint64_t(1) << Bits) - 1;
    if (!Reloc.PCRelativeFromInstructionEnd &&
        (Reloc.TargetVA & Mask) != (Reloc.EncodedValue & Mask))
      continue;
    NdVar Candidate{VnodeSpace::CONST, Reloc.TargetVA, 8, Reloc.Provenance,
                    Reloc.TargetOwnerVA};
    if (X86.encoding.disp_size != 0 && Reloc.Width == X86.encoding.disp_size &&
        Reloc.FieldVA == Insn->address + X86.encoding.disp_offset &&
        (static_cast<uint64_t>(X86.disp) & Mask) ==
            (Reloc.EncodedValue & Mask)) {
      if (S.RelocatedDisplacement &&
          (*S.RelocatedDisplacement != Candidate ||
           S.RelocatedDisplacementIsCompleteAddress !=
               Reloc.PCRelativeFromInstructionEnd))
        ConflictingDisplacementOwners = true;
      else {
        S.RelocatedDisplacement = Candidate;
        S.RelocatedDisplacementIsCompleteAddress =
            Reloc.PCRelativeFromInstructionEnd;
      }
    }
    if ((!Reloc.PCRelativeFromInstructionEnd ||
         Reloc.Provenance == ConstantAddressProvenance::CodeAddress) &&
        ImmediateOperand && X86.encoding.imm_size != 0 &&
        Reloc.Width == X86.encoding.imm_size &&
        Reloc.FieldVA == Insn->address + X86.encoding.imm_offset &&
        (Reloc.PCRelativeFromInstructionEnd ||
         (static_cast<uint64_t>(ImmediateOperand->imm) & Mask) ==
             (Reloc.EncodedValue & Mask))) {
      if (S.RelocatedImmediate && *S.RelocatedImmediate != Candidate)
        ConflictingImmediateOwners = true;
      else
        S.RelocatedImmediate = Candidate;
    }
  }

  for (const RelocatedScalarOperand &Scalar : ScalarRelocs) {
    if (Scalar.Semantics !=
            RelocatedScalarOperand::Kind::X86ELFUnrelocatedImmediate ||
        !ImmediateOperand ||
        (Insn->id != X86_INS_MOV && Insn->id != X86_INS_MOVABS &&
         Insn->id != X86_INS_PUSH) ||
        Scalar.Width == 0 || Scalar.Width > 8 ||
        Scalar.Width != X86.encoding.imm_size ||
        Scalar.FieldVA != Insn->address + X86.encoding.imm_offset ||
        S.RelocatedImmediate || ConflictingImmediateOwners)
      continue;
    const uint64_t Mask = Scalar.Width == 8
                              ? ~uint64_t{0}
                              : (uint64_t{1} << (Scalar.Width * 8)) - 1;
    if ((static_cast<uint64_t>(ImmediateOperand->imm) & Mask) ==
        (Scalar.EncodedValue & Mask))
      S.RelocatedImmediate = NdVar::scalar(
          static_cast<uint64_t>(ImmediateOperand->imm), ImmediateOperand->size);
  }

  // Bind i386 GOTPC only to the exact encoded immediate of `addl imm32,reg`.
  // A memory-form ADD may contain both a displacement and an equal immediate;
  // instruction membership plus numeric equality is therefore insufficient.
  std::optional<RelocatedScalarOperand> ExactGOTPC;
  bool AmbiguousGOTPC = false;
  if (TargetArch == Arch::X86 && Insn->id == X86_INS_ADD && X86.op_count == 2 &&
      X86.operands[0].type == X86_OP_REG &&
      X86.operands[1].type == X86_OP_IMM && X86.encoding.imm_size == 4) {
    for (const RelocatedScalarOperand &Reloc : ScalarRelocs) {
      if (Reloc.Semantics != RelocatedScalarOperand::Kind::I386ELFGOTPC ||
          Reloc.Width != X86.encoding.imm_size ||
          Reloc.FieldVA != Insn->address + X86.encoding.imm_offset ||
          static_cast<uint32_t>(Reloc.EncodedValue) !=
              static_cast<uint32_t>(X86.operands[1].imm))
        continue;
      if (ExactGOTPC) {
        AmbiguousGOTPC = true;
        break;
      }
      ExactGOTPC = Reloc;
    }
  }
  if (AmbiguousGOTPC)
    ExactGOTPC.reset();
  std::optional<RelocatedScalarOperand> ExactAmbiguousGOTOFF;
  bool ConflictingAmbiguousGOTOFF = false;
  if (TargetArch == Arch::X86 && X86.encoding.disp_size == 4) {
    for (const RelocatedScalarOperand &Reloc : ScalarRelocs) {
      if (Reloc.Semantics !=
              RelocatedScalarOperand::Kind::I386ELFAmbiguousGOTOFF ||
          Reloc.Width != X86.encoding.disp_size ||
          Reloc.FieldVA != Insn->address + X86.encoding.disp_offset ||
          static_cast<uint32_t>(Reloc.EncodedValue) !=
              static_cast<uint32_t>(X86.disp))
        continue;
      if (ExactAmbiguousGOTOFF) {
        ConflictingAmbiguousGOTOFF = true;
        break;
      }
      ExactAmbiguousGOTOFF = Reloc;
    }
  }
  if (ConflictingAmbiguousGOTOFF)
    ExactAmbiguousGOTOFF.reset();
  if (ExactAmbiguousGOTOFF) {
    S.HasAmbiguousI386GOTOFFDisplacement = true;
    S.AmbiguousI386GOTOFFFieldVA = ExactAmbiguousGOTOFF->FieldVA;
    S.AmbiguousI386GOTOFFEncodedValue = ExactAmbiguousGOTOFF->EncodedValue;
    S.AmbiguousI386GOTOFFWidth = ExactAmbiguousGOTOFF->Width;
  }
  // Two loader owners for the same encoded field are corrupt/ambiguous
  // provenance.  Falling back to a raw immediate would freeze the old VA, so
  // reject the instruction before emitting any LowIR instead.
  if (ConflictingDisplacementOwners || ConflictingImmediateOwners)
    throw UnliftedInstruction(S.Addr, Insn->mnemonic, Insn->op_str);

  // Cleared per instruction; the FNINIT/FNCLEX handler sets it so the CFG
  // builder treats this as an absolute x87 TOP reset, not a relative push/pop.
  FpuReset = false;

  // get-PC thunk: capture whether the previous instruction was a `call $+5`, so
  // the POP handler can resolve this instruction's destination to the constant
  // PC.  Cleared each instruction; the CALL handler re-arms it for the next.
  GetPcArmedThisInsn = GetPcPending && Insn->address == GetPcValue;
  GetPcPending = false;

  const unsigned Id = Insn->id;

  bool Handled = liftCore(S, Insn, X86) || liftControl(S, Insn, X86) ||
                 liftAtomic(S, Insn, X86) || liftString(S, Insn, X86) ||
                 liftFPU(S, Insn, X86) || liftExt(S, Insn, X86) ||
                 liftSIMD(S, Insn, X86) || liftSIMDAVX(S, Insn, X86) ||
                 liftSIMDLegacy(S, Insn, X86);

  if (!Handled || Ops.size() == S.OpsStart) {
    if (UndefinedEffects) {
      UndefinedEffects->Coverage = LowUndefinedCoverage::Unsupported;
      UndefinedEffects->Diagnostic =
          Handled ? "instruction produced no semantic operations"
                  : "instruction has no semantic lifter";
    }
    throw UnliftedInstruction(S.Addr, Insn->mnemonic, Insn->op_str);
  }

  // A decoder can know a register that the architectural state model has not
  // learned yet.  Never let its invalid sentinel become a real LowIR location:
  // erase the entire instruction transaction and use the same fail-closed
  // contract as an instruction with no semantic handler.
  // Collect candidates for the architectural zero extensions below while
  // validating the emitted registers. None of those extensions produces a
  // narrow destination of its own.
  uint64_t HighestRegister = 0;
  bool WritesDword = false;
  bool HasUnmappedRegister = false;
  for (size_t I = S.OpsStart; I < Ops.size() && !HasUnmappedRegister; ++I) {
    const NdVar &Out = Ops[I].Output;
    if (Out.Space == VnodeSpace::REG) {
      HighestRegister = std::max(HighestRegister, Out.Offset);
      WritesDword |= Out.Size == 4;
      HasUnmappedRegister = isUnmappedRegister(Out);
    }
    for (uint8_t Input = 0; Input < Ops[I].NumInputs && !HasUnmappedRegister;
         ++Input)
      HasUnmappedRegister = isUnmappedRegister(Ops[I].Inputs[Input]);
  }
  if (HasUnmappedRegister) {
    if (UndefinedEffects) {
      UndefinedEffects->Coverage = LowUndefinedCoverage::Unsupported;
      UndefinedEffects->Diagnostic = "instruction uses an unmapped register";
    }
    throw UnliftedInstruction(S.Addr, Insn->mnemonic, Insn->op_str);
  }

  // A probe has no relocations or state audits. The destination
  // extensions below cannot change a transfer or any of its inputs.
  if (S.ControlFlowOnly) {
    Rollback.release();
    return;
  }

  if (ExactGOTPC) {
    const RegInfo Destination =
        mapCapstoneReg(static_cast<x86_reg>(X86.operands[0].reg));
    const NdVar ExpectedOutput =
        NdVar::reg(Destination.Offset, Destination.Size);
    const LowOp *ExactAdd = nullptr;
    uint8_t ExactInput = 0;
    for (size_t I = S.OpsStart; I < Ops.size(); ++I) {
      const LowOp &Op = Ops[I];
      if (Op.Addr != Insn->address || Op.Opcode != NdOp::INT_ADD ||
          Op.Output != ExpectedOutput)
        continue;
      unsigned MatchingInputs = 0;
      uint8_t MatchingInput = 0;
      for (uint8_t Input = 0; Input < Op.NumInputs; ++Input)
        if (Op.Inputs[Input].isConst() && Op.Inputs[Input].Size == 4 &&
            Op.Inputs[Input].Provenance == ConstantAddressProvenance::Scalar &&
            static_cast<uint32_t>(Op.Inputs[Input].Offset) ==
                static_cast<uint32_t>(ExactGOTPC->EncodedValue)) {
          ++MatchingInputs;
          MatchingInput = Input;
        }
      if (MatchingInputs != 1)
        continue;
      if (ExactAdd) {
        ExactAdd = nullptr;
        break;
      }
      ExactAdd = &Op;
      ExactInput = MatchingInput;
    }
    if (ExactAdd)
      LastScalarOperandOccurrence = {
          ExactGOTPC->FieldVA,
          Insn->address,
          ExactAdd->Seq,
          ExactGOTPC->Width,
          ExactInput,
          ExactGOTPC->EncodedValue,
          RelocatedInstructionScalarOperandOccurrence::OperandKind::
              I386ELFGOTPC,
          ExactAdd->Opcode,
          ExactAdd->Output};
  }
  if (S.AmbiguousI386GOTOFFOccurrence &&
      !S.ConflictingAmbiguousI386GOTOFFUses) {
    if (LastScalarOperandOccurrence)
      LastScalarOperandOccurrence.reset();
    else
      LastScalarOperandOccurrence = S.AmbiguousI386GOTOFFOccurrence;
  }

  // A VEX/EVEX 128- or 256-bit *destination* write also defines the remainder
  // of the corresponding ZMM register as zero. Detect writes from emitted
  // LowIR rather than operand
  // position: this excludes memory destinations and read-only vector operands
  // such as VUCOMISS/VTEST, and remains correct for handlers with implicit or
  // unusual operand layouts. Legacy SSE reaches the same XMM offsets without a
  // VEX/EVEX prefix and therefore keeps the prior high half.
  if (HighestRegister >= x86reg::XMM0 &&
      hasVexOrEvexEncoding(Insn, TargetArch == Arch::X64)) {
    uint16_t ClearUpper[x86reg::VectorRegCount] = {};
    const size_t End = Ops.size();
    for (size_t I = S.OpsStart; I < End; ++I) {
      const NdVar &Out = Ops[I].Output;
      if (Out.Space != VnodeSpace::REG || (Out.Size != 16 && Out.Size != 32) ||
          Out.Offset < x86reg::XMM0)
        continue;
      uint64_t Delta = Out.Offset - x86reg::XMM0;
      if (Delta % x86reg::VectorRegStride != 0)
        continue;
      unsigned Index = static_cast<unsigned>(Delta / x86reg::VectorRegStride);
      if (Index < x86reg::VectorRegCount)
        ClearUpper[Index] = std::max(ClearUpper[Index], Out.Size);
    }
    for (unsigned Index = 0; Index < x86reg::VectorRegCount; ++Index) {
      if (!ClearUpper[Index])
        continue;
      const uint64_t Offset = x86reg::vectorReg(Index);
      S.emit(NdOp::INT_ZEXT, NdVar::reg(Offset, 64),
             {NdVar::reg(Offset, ClearUpper[Index])});
    }
  }

  // KANDB/W/D and the other narrow opmask forms clear every bit above their
  // encoded width.  Keep K registers as 64-bit state containers while letting
  // each handler operate at its instruction-defined width.
  if (HighestRegister >= x86reg::OpmaskBase) {
    uint16_t ClearUpper[x86reg::OpmaskRegCount] = {};
    const size_t End = Ops.size();
    for (size_t I = S.OpsStart; I < End; ++I) {
      const NdVar &Out = Ops[I].Output;
      if (Out.Space != VnodeSpace::REG || Out.Size >= 8 || Out.Size == 0 ||
          Out.Offset < x86reg::OpmaskBase)
        continue;
      const uint64_t Delta = Out.Offset - x86reg::OpmaskBase;
      if (Delta % x86reg::OpmaskRegStride != 0)
        continue;
      const unsigned Index =
          static_cast<unsigned>(Delta / x86reg::OpmaskRegStride);
      if (Index < x86reg::OpmaskRegCount)
        ClearUpper[Index] = std::max(ClearUpper[Index], Out.Size);
    }
    for (unsigned Index = 0; Index < x86reg::OpmaskRegCount; ++Index) {
      if (!ClearUpper[Index])
        continue;
      const uint64_t Offset = x86reg::opmaskReg(Index);
      S.emit(NdOp::INT_ZEXT, NdVar::reg(Offset, 8),
             {NdVar::reg(Offset, ClearUpper[Index])});
    }
  }

  // The 8- or 16-bit destination of an APX instruction with EVEX.ND set
  // loses its upper bits too.  A handler that writes the whole register
  // itself, as SETZUcc and IMUL with ZU do, leaves nothing to add.
  if (TargetArch == Arch::X64 && X86.op_count != 0 &&
      X86.operands[0].type == X86_OP_REG && writesWholeApxDestination(Insn)) {
    const RegInfo Dst =
        mapCapstoneReg(static_cast<x86_reg>(X86.operands[0].reg));
    uint16_t LastWriteSize = 0;
    for (size_t I = S.OpsStart; I < Ops.size(); ++I) {
      const NdVar &Out = Ops[I].Output;
      if (Out.Space == VnodeSpace::REG && Out.Offset == Dst.Offset)
        LastWriteSize = Out.Size;
    }
    if (x86reg::isGeneralRegOffset(Dst.Offset) &&
        (LastWriteSize == 1 || LastWriteSize == 2))
      S.emit(NdOp::INT_ZEXT, NdVar::reg(Dst.Offset, 8),
             {NdVar::reg(Dst.Offset, LastWriteSize)});
  }

  // x86-64: writing to a 32-bit register implicitly zero-extends to 64 bits.
  if (TargetArch == Arch::X64 && WritesDword) {
    size_t End = Ops.size();
    for (size_t I = S.OpsStart; I < End; ++I) {
      auto &Op = Ops[I];
      if (Op.Output.Space != VnodeSpace::REG)
        continue;
      if (Op.Output.Size != 4)
        continue;
      uint64_t ROffs = Op.Output.Offset;
      if (!x86reg::isGeneralRegOffset(ROffs))
        continue;
      S.emit(NdOp::INT_ZEXT, NdVar::reg(ROffs, 8), {NdVar::reg(ROffs, 4)});
    }
  }

  LowInstructionPreservedState PreservedDraft;
  if (PreservedState && Handled && Strict && TargetArch == Arch::X64 &&
      Ops.size() > S.OpsStart &&
      (hasAuditedLegacyIntegerForm(Insn, TargetArch) ||
       nativestateaudit::swapgsForm(Insn, TargetArch) ||
       nativestateaudit::cpuQueryForm(Insn, TargetArch) ||
       readprefetchaudit::form(Insn, TargetArch) ||
       (Insn->id == X86_INS_MOVNTDQ &&
        vectormoveaudit::form(Insn, TargetArch)) ||
       (Insn->id == X86_INS_SFENCE &&
        nativestateaudit::memoryFenceForm(Insn, TargetArch))) &&
      opaqueaudit::hasLegacyIntegerBankAudit(Insn->id)) {
    PreservedDraft.Audit = LowPreservedStateAudit::LegacyIntegerV1;
    PreservedDraft.StateSet = LowPreservedStateSet::LegacyIntegerOpaqueV1;
    PreservedDraft.SemanticsVersion = 1;
    PreservedDraft.Architecture = Arch::X64;
    PreservedDraft.Address = Insn->address;
    PreservedDraft.Size = Insn->size;
    PreservedDraft.OpCount = Ops.size() - S.OpsStart;
    PreservedDraft.NativeBytesDigest = llvm::toHex(
        llvm::SHA256::hash(llvm::ArrayRef<uint8_t>(Insn->bytes, Insn->size)),
        true);
    PreservedDraft.OperationDigest = lowUndefinedOperationDigest(
        llvm::ArrayRef<LowOp>(Ops).drop_front(S.OpsStart));
  }

  if (UndefinedEffects || Transfer) {
    EffectsDraft.OpCount = Ops.size() - S.OpsStart;
    if (UndefinedEffects)
      EffectsDraft.OperationDigest = lowUndefinedOperationDigest(
          llvm::ArrayRef<LowOp>(Ops).drop_front(S.OpsStart));
    const bool Logic = undefinedflags::logicLeavesAFUndefined(Id);
    const bool HasLogicEffect =
        EffectsDraft.Effects.size() == 1 &&
        EffectsDraft.Effects.front().Output == NdVar::reg(x86reg::AF, 1) &&
        EffectsDraft.Effects.front().BitOffset == 0 &&
        EffectsDraft.Effects.front().BitCount == 1 &&
        !EffectsDraft.Effects.front().When &&
        EffectsDraft.Effects.front().AfterOp > 0 &&
        EffectsDraft.Effects.front().AfterOp <= EffectsDraft.OpCount;
    const bool HasExpectedEffects =
        shiftundefined::isSingleShift(Id) || shiftundefined::isRotate(Id)
            ? shiftundefined::matches(
                  Id, X86, llvm::ArrayRef<LowOp>(Ops).drop_front(S.OpsStart),
                  EffectsDraft)
        : bitundefined::isBitTest(Id)
            ? bitundefined::matches(
                  llvm::ArrayRef<LowOp>(Ops).drop_front(S.OpsStart),
                  EffectsDraft)
        : doubleshiftundefined::isDoubleShift(Id)
            ? doubleshiftundefined::matches(
                  X86, llvm::ArrayRef<LowOp>(Ops).drop_front(S.OpsStart),
                  EffectsDraft)
        : tbm::isInstruction(Id)
            ? tbm::matches(llvm::ArrayRef<LowOp>(Ops).drop_front(S.OpsStart),
                           EffectsDraft)
        : Id == X86_INS_BEXTR
            ? bextr::matches(Insn,
                             llvm::ArrayRef<LowOp>(Ops).drop_front(S.OpsStart),
                             EffectsDraft)
        : bitcount::isInstruction(Id)
            ? bitcount::matches(
                  Insn, llvm::ArrayRef<LowOp>(Ops).drop_front(S.OpsStart),
                  EffectsDraft)
        : bmilogic::isInstruction(Id)
            ? bmilogic::matches(
                  Insn, llvm::ArrayRef<LowOp>(Ops).drop_front(S.OpsStart),
                  EffectsDraft)
        : ((Id == X86_INS_SYSRET &&
            nativestateaudit::sysretForm(Insn, TargetArch)) ||
           (Id == X86_INS_SYSEXIT &&
            nativestateaudit::fastSystemForm(Insn, TargetArch)))
            ? compatibilityreturn::matches(
                  llvm::ArrayRef<LowOp>(Ops).drop_front(S.OpsStart),
                  EffectsDraft)
        : registermoveundefined::form(Insn, TargetArch)
            ? registermoveundefined::matches(
                  llvm::ArrayRef<LowOp>(Ops).drop_front(S.OpsStart),
                  EffectsDraft)
        : multiplyundefined::form(Insn, TargetArch)
            ? multiplyundefined::matches(
                  llvm::ArrayRef<LowOp>(Ops).drop_front(S.OpsStart),
                  EffectsDraft)
        : divisionundefined::form(Insn, TargetArch)
            ? divisionundefined::matches(
                  llvm::ArrayRef<LowOp>(Ops).drop_front(S.OpsStart),
                  EffectsDraft)
        : decimaladjust::form(Insn, TargetArch)
            ? decimaladjust::matches(
                  Insn, TargetArch,
                  llvm::ArrayRef<LowOp>(Ops).drop_front(S.OpsStart),
                  EffectsDraft)
        : Logic ? HasLogicEffect
                : EffectsDraft.Effects.empty();
    if (!Strict) {
      EffectsDraft.Diagnostic =
          "undefined-output coverage requires strict lifting";
    } else if (EffectsDraft.OpCount == 0 ||
               (!hasAuditedLegacyIntegerForm(Insn, TargetArch) &&
                !vectormoveaudit::form(Insn, TargetArch) &&
                !nativestateaudit::form(Insn, TargetArch) &&
                !registermoveundefined::form(Insn, TargetArch) &&
                !divisionundefined::form(Insn, TargetArch) &&
                !decimaladjust::form(Insn, TargetArch) &&
                !multiplyundefined::form(Insn, TargetArch) &&
                !tbm::form(Insn, TargetArch) &&
                !bextr::form(Insn, TargetArch) &&
                !bitcount::form(Insn, TargetArch) &&
                !bmilogic::form(Insn, TargetArch) &&
                !bmi2::form(Insn, TargetArch) &&
                !adx::form(Insn, TargetArch))) {
      EffectsDraft.Diagnostic =
          "instruction form has no complete undefined-output audit";
    } else if (!HasExpectedEffects) {
      EffectsDraft.Diagnostic =
          "instruction effects do not match its undefined-output audit";
    } else {
      EffectsDraft.Coverage = LowUndefinedCoverage::Complete;
    }
    if (EffectsDraft.Coverage != LowUndefinedCoverage::Complete)
      EffectsDraft.Effects.clear();
    if (Transfer) {
      Transfer->Complete =
          EffectsDraft.Coverage == LowUndefinedCoverage::Complete;
      Transfer->Effects = std::move(EffectsDraft.Effects);
    } else {
      *UndefinedEffects = std::move(EffectsDraft);
    }
  }
  if (PreservedState)
    *PreservedState = std::move(PreservedDraft);
  Rollback.release();
}

// ===----------------------------------------------------------------------===//
// Decode-time instruction classification
// ===----------------------------------------------------------------------===//

namespace {

// The VEX/EVEX FP-compare pseudo-ops (vcmpltps, vcmpleps, ...) all decode to
// the generic X86_INS_VCMP id; capstone keeps the width only in the mnemonic
// suffix. Re-derive the width-specific id so the lifter can pick the right lane
// size, reading the predicate from the trailing immediate byte.
void fixupVexCompareId(cs_insn *I) {
  const char *M = I->mnemonic;
  if (M[0] != 'v' || M[1] != 'c' || M[2] != 'm' || M[3] != 'p')
    return;
  size_t L = std::strlen(M);
  if (L < 6)
    return;
  char Wide = M[L - 2], Last = M[L - 1];
  if (Last == 's')
    I->id = (Wide == 'p') ? X86_INS_VCMPPS : X86_INS_VCMPSS;
  else if (Last == 'd')
    I->id = (Wide == 'p') ? X86_INS_VCMPPD : X86_INS_VCMPSD;
}

} // anonymous namespace

void X86Lifter::fixupDecodedInsn(cs_insn *I) { fixupVexCompareId(I); }

bool X86Lifter::isTerminalStateTransfer(const cs_insn *I) {
  switch (I->id) {
  case X86_INS_RETF:
  case X86_INS_RETFQ:
  case X86_INS_LJMP:
  case X86_INS_IRET:
  case X86_INS_IRETD:
  case X86_INS_IRETQ:
  case X86_INS_UIRET:
  case X86_INS_ERETS:
  case X86_INS_ERETU:
  case X86_INS_SYSRET:
  case X86_INS_SYSRETQ:
  case X86_INS_SYSEXIT:
  case X86_INS_SYSEXITQ:
  case X86_INS_SYSENTER:
  case X86_INS_SKINIT:
    return true;
  default:
    return false;
  }
}

bool X86Lifter::isFunctionTerminator(const cs_insn *I) {
  if (isResumableTrap(I) || isTerminalStateTransfer(I))
    return true;
  switch (I->id) {
  case X86_INS_RET:
  case X86_INS_JMP:
  case X86_INS_JMPABS:
  case X86_INS_UD0:
  case X86_INS_UD1:
  case X86_INS_UD2:
    return true;
  case X86_INS_INT:
    // Windows `int 29h` is __fastfail: it never returns (MedNoReturn agrees).
    // `int imm8` is CD ib, so the vector is the instruction's last byte, which
    // a decode without operand detail still reads: an entry check decodes so.
    return I->size >= x86::kIntImm8Len &&
           I->bytes[I->size - x86::kIntImm8Len] == x86::kIntImm8 &&
           isX86NoReturnInterrupt(I->bytes[I->size - 1]);
  default:
    return false;
  }
}

bool X86Lifter::isReturn(const cs_insn *I) {
  switch (I->id) {
  case X86_INS_RET:
    return true;
  default:
    return false;
  }
}

bool X86Lifter::isResumableTrap(const cs_insn *I) {
  if (I->id == X86_INS_INT3 || I->id == X86_INS_INT1)
    return true;
  // The long spelling `int 3` lifts to the same debugger breakpoint as CC.
  // Read its encoded vector so classification also works without detail.
  return I->id == X86_INS_INT && I->size >= x86::kIntImm8Len &&
         I->bytes[I->size - x86::kIntImm8Len] == x86::kIntImm8 &&
         I->bytes[I->size - 1] == 3;
}

va_t X86Lifter::directCallTarget(const cs_insn *I) {
  if (!I->detail)
    return InvalidVA;
  const cs_x86 &X = I->detail->x86;
  if (I->id == X86_INS_CALL && X.op_count >= 1 &&
      X.operands[0].type == X86_OP_IMM)
    return static_cast<va_t>(X.operands[0].imm);
  return InvalidVA;
}

std::optional<uint64_t> X86Lifter::returnImmediate(const cs_insn *I) {
  if (!I->detail)
    return std::nullopt;
  if (I->id != X86_INS_RET && I->id != X86_INS_RETF && I->id != X86_INS_RETFQ)
    return std::nullopt;
  const cs_x86 &X = I->detail->x86;
  if (X.op_count < 1 || X.operands[0].type != X86_OP_IMM)
    return std::nullopt;
  return static_cast<uint64_t>(X.operands[0].imm);
}

va_t X86Lifter::pcRelCodeRefTarget(const cs_insn *I) {
  if (!I->detail || I->id != X86_INS_LEA)
    return InvalidVA;
  const cs_x86 &X = I->detail->x86;
  if (X.op_count < 2 || X.operands[1].type != X86_OP_MEM)
    return InvalidVA;
  const auto &M = X.operands[1].mem;
  // Only a pure RIP/EIP base with no index is a single fixed address-of; an
  // index register means a runtime-indexed table, not a function pointer.
  if ((M.base != X86_REG_RIP && M.base != X86_REG_EIP) ||
      M.index != X86_REG_INVALID)
    return InvalidVA;
  if (M.base == X86_REG_EIP) {
    const uint32_t NextEIP = static_cast<uint32_t>(I->address + I->size);
    return static_cast<va_t>(NextEIP + static_cast<uint32_t>(M.disp));
  }
  return static_cast<va_t>(I->address + I->size + static_cast<int64_t>(M.disp));
}

} // namespace neverd
