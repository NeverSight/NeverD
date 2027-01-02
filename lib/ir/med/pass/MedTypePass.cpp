//===- MedTypePass.cpp - Type inference pass for MedIR -----------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// MedIR type inference pass implementation. Infers return types,
/// parameter types, and local variable types from data-flow patterns
/// using architecture-agnostic queries via TargetRegInfo.
///
//===----------------------------------------------------------------------===//

#include "neverd/ir/med/MedTypePass.h"

#include "../../../safety/StackSlotFlow.h"

#include "neverd/ArchSupport.h"
#include "neverd/ir/FloatingCallArguments.h"
#include "neverd/ir/Limits.h"
#include "neverd/ir/SourceABI.h"
#include "neverd/ir/TargetRegInfo.h"
#include "neverd/ir/intrinsics/AArch64/AArch64AddressMemory.h"
#include "neverd/ir/intrinsics/Intrinsics.h"
#include "neverd/ir/intrinsics/PowerPC/PowerPCVMX.h"
#include "neverd/ir/low/CallRegisterEffects.h"
#include "neverd/ir/med/IntrinsicShapes.h"
#include "neverd/ir/med/MIPS/MIPSIntrinsicShapes.h"
#include "neverd/ir/med/MedDispatchSlots.h"
#include "neverd/ir/med/MedSourceParameterUses.h"
#include "neverd/ir/med/MedStackAlignment.h"
#include "neverd/ir/med/MedStackGuard.h"
#include "neverd/ir/med/X86/X86AddressIndex.h"
#include "neverd/ir/med/X86/X86LinuxCall.h"
#include "neverd/ir/med/X86/X86NativeMemory.h"

#include "llvm/ADT/DenseMap.h"
#include "llvm/ADT/DenseSet.h"
#include "llvm/ADT/STLExtras.h"
#include "llvm/ADT/STLFunctionalExtras.h"
#include "llvm/ADT/SmallBitVector.h"
#include "llvm/ADT/SmallPtrSet.h"
#include "llvm/ADT/SmallVector.h"

#include <algorithm>
#include <deque>
#include <functional>
#include <iterator>
#include <limits>
#include <map>
#include <optional>
#include <set>
#include <string>
#include <tuple>
#include <vector>

namespace neverd {

//===----------------------------------------------------------------------===//
// Return type inference
//===----------------------------------------------------------------------===//

// Whether \p Opc is a scalar floating-point producing operation.
static bool isFloatProducer(NdOp Opc) {
  return Opc == NdOp::FLOAT_ADD || Opc == NdOp::FLOAT_SUB ||
         Opc == NdOp::FLOAT_MULT || Opc == NdOp::FLOAT_DIV ||
         Opc == NdOp::FLOAT_FMA || Opc == NdOp::FLOAT_NEG ||
         Opc == NdOp::FLOAT_ABS || Opc == NdOp::FLOAT_SQRT ||
         Opc == NdOp::FLOAT_CEIL || Opc == NdOp::FLOAT_FLOOR ||
         Opc == NdOp::FLOAT_ROUND || Opc == NdOp::FLOAT_MIN ||
         Opc == NdOp::FLOAT_MAX || Opc == NdOp::FLOAT_MINNUM ||
         Opc == NdOp::FLOAT_MAXNUM || Opc == NdOp::FLOAT_FLOAT2FLOAT ||
         Opc == NdOp::FLOAT_INT2FLOAT || Opc == NdOp::FLOAT_UINT2FLOAT ||
         Opc == NdOp::FLOAT_ROUNDEVEN;
}

static bool isFloatCompare(NdOp Opc) {
  return Opc == NdOp::FLOAT_EQUAL || Opc == NdOp::FLOAT_NOTEQUAL ||
         Opc == NdOp::FLOAT_LESS || Opc == NdOp::FLOAT_LESSEQUAL;
}

static uint16_t floatProducerBytes(const MedOp &Op) {
  if (isFloatProducer(Op.Opcode))
    return Op.Output.Size;
  if (hasValidMedIntrinsicId(Op) && Op.NumInputs == 3 && Op.Output.Size == 8 &&
      Op.Inputs[1].Size == 8 && Op.Inputs[2].Size == 8 &&
      (Op.Inputs[0].ConstVal == unsigned(Intrinsic::PPCFAdd) ||
       Op.Inputs[0].ConstVal == unsigned(Intrinsic::PPCFMul)))
    return 8;
  if (mipsScalarMedShapeIsValid(Op)) {
    const auto Id = static_cast<Intrinsic>(Op.Inputs[0].ConstVal);
    if (mips::isScalarFPArithmetic(Id)) {
      const auto &Operation = mips::scalarFPOperation(Id);
      if (Operation.hasFloatingResult())
        return Operation.OutputBytes;
    }
  }
  return 0;
}

static bool isBitwise(NdOp Opc) {
  return Opc == NdOp::INT_AND || Opc == NdOp::INT_OR || Opc == NdOp::INT_XOR ||
         Opc == NdOp::INT_NOT;
}

static uint16_t
maskedFloatSize(const std::map<std::pair<int, int>, const MedOp *> &Defs,
                const MedOp &Bitwise, int Depth);

// The byte size of the scalar floating-point value a write to the FP return
// register carries, or 0 if the value is not floating-point.  The lifter
// materializes an XMM write as `CONCAT(preserved-high, fp-low)` (the scalar
// result occupies the low lane, input 1), so the FP signal is reached through
// the CONCAT / COPY / SUBBYTES chain, not just a bare FLOAT_* opcode.
static uint16_t
fpReturnElemSize(const std::map<std::pair<int, int>, const MedOp *> &Defs,
                 const MedVar &V, int Depth, bool ThroughMasks = true) {
  if (Depth > ::neverd::limits::ir::kMedTypePassFpReturnElemSizeDepthLimit ||
      V.Kind == MedVar::Const)
    return 0;
  auto It = Defs.find({V.Id, V.SSAVer});
  if (It == Defs.end())
    return 0;
  const MedOp *Def = It->second;
  if ((Def->Opcode == NdOp::SUBBYTES && Def->NumInputs == 2 &&
       Def->Inputs[1].isConst()) ||
      (Def->Opcode == NdOp::COPY && Def->NumInputs == 1)) {
    const MedVar *Carrier = &V;
    uint64_t Offset = 0;
    const unsigned Bytes = V.Size;
    bool CompleteSpan = true;
    for (unsigned Step = 0;
         Step < ::neverd::limits::ir::kMedTypePassFpReturnElemSizeStepLimit &&
         !Carrier->isConst();
         ++Step) {
      const auto Producer = Defs.find({Carrier->Id, Carrier->SSAVer});
      if (Producer == Defs.end())
        break;
      const MedOp &Source = *Producer->second;
      if (Offset > Source.Output.Size || Bytes > Source.Output.Size - Offset)
        CompleteSpan = false;
      if (Source.Opcode == NdOp::INTRINSIC && Source.NumInputs &&
          Source.Inputs[0].isConst()) {
        const auto Id = static_cast<Intrinsic>(Source.Inputs[0].ConstVal);
        if (isX86FPStateIntrinsic(Id))
          return CompleteSpan
                     ? static_cast<uint16_t>(x86FPStateNumericalSliceSize(
                           Id, x86FPStateMedShape(Source), Offset, Bytes))
                     : 0;
      }
      if (Source.Opcode == NdOp::SUBBYTES && Source.NumInputs == 2 &&
          Source.Inputs[1].isConst()) {
        const uint64_t NextOffset = Source.Inputs[1].ConstVal;
        // Keeping the complete span prevents a high or shortened view of
        // a numerical slice from inheriting its original scalar FP width.
        if (NextOffset > Source.Inputs[0].Size ||
            Offset > Source.Inputs[0].Size - NextOffset ||
            Bytes > Source.Inputs[0].Size - NextOffset - Offset)
          return 0;
        Offset += NextOffset;
      } else if (Source.Opcode == NdOp::COPY && Source.NumInputs == 1) {
        // A later widening copy cannot recover bytes an earlier copy lost.
        // Track that loss to the state owner without changing the existing
        // inference contract for ordinary FLOAT producers.
        if (Offset > Source.Inputs[0].Size ||
            Bytes > Source.Inputs[0].Size - Offset)
          CompleteSpan = false;
      } else
        break;
      Carrier = &Source.Inputs[0];
    }
  }
  if (Def->Opcode == NdOp::INTRINSIC && Def->NumInputs &&
      Def->Inputs[0].isConst()) {
    const auto Id = static_cast<Intrinsic>(Def->Inputs[0].ConstVal);
    if (isX86FPApprox12Intrinsic(Id))
      return static_cast<uint16_t>(x86FPStateNumericalSliceSize(
          Id, x86FPStateMedShape(*Def), 0, V.Size));
  }
  // The state primitive's aggregate and MXCSR words are raw carriers. Only
  // its exact numerical slice above establishes a scalar FP return.
  if (Def->Opcode == NdOp::INTRINSIC && Def->NumInputs &&
      Def->Inputs[0].isConst() &&
      isX86FPStateIntrinsic(static_cast<Intrinsic>(Def->Inputs[0].ConstVal)))
    return 0;
  if (Def->Opcode == NdOp::INTRINSIC && Def->NumInputs >= 3 &&
      Def->Inputs[0].isConst() &&
      static_cast<Intrinsic>(Def->Inputs[0].ConstVal) ==
          Intrinsic::A64_Frecpx) {
    const MedVar &ElemSize = Def->Inputs[Def->NumInputs - 1];
    if (ElemSize.isConst() &&
        (ElemSize.ConstVal == 2 || ElemSize.ConstVal == 4 ||
         ElemSize.ConstVal == 8))
      return static_cast<uint16_t>(ElemSize.ConstVal);
  }
  if (const auto Bytes = floatProducerBytes(*Def))
    return Bytes <= 4 ? 4 : 8;
  if (Def->Opcode == NdOp::CONCAT && Def->NumInputs >= 2)
    return fpReturnElemSize(Defs, Def->Inputs[1], Depth + 1,
                            ThroughMasks); // low lane
  if (isBitwise(Def->Opcode))
    return ThroughMasks ? maskedFloatSize(Defs, *Def, Depth) : 0;
  // A choice between floating-point values: minsd/maxsd select one of the
  // two operands a floating-point compare ordered.
  if (Def->Opcode == NdOp::SELECT && Def->NumInputs == 3) {
    const uint16_t Chosen = std::max(
        fpReturnElemSize(Defs, Def->Inputs[1], Depth + 1, ThroughMasks),
        fpReturnElemSize(Defs, Def->Inputs[2], Depth + 1, ThroughMasks));
    if (Chosen)
      return Chosen;
    const MedVar &Cond = Def->Inputs[0];
    const auto CondDef =
        Cond.isConst() ? Defs.end() : Defs.find({Cond.Id, Cond.SSAVer});
    if (CondDef != Defs.end() && isFloatCompare(CondDef->second->Opcode) &&
        (Def->Output.Size == 4 || Def->Output.Size == 8))
      return Def->Output.Size;
    return 0;
  }
  if ((Def->Opcode == NdOp::COPY || Def->Opcode == NdOp::SUBBYTES) &&
      Def->NumInputs >= 1)
    return fpReturnElemSize(Defs, Def->Inputs[0], Depth + 1, ThroughMasks);
  // A floating-point shuffle/pack intrinsic assembling the FP return register
  // from scalar FP values — e.g. x86 `unpcklps` packing two floats into XMM0
  // for a `struct{float,float}` returned in one SSE register.  It is FP iff a
  // source is FP; the packed result is carried in the 16-byte XMM/V return
  // type, so the exact element size only signals "is floating point" here.
  if (Def->Opcode == NdOp::INTRINSIC) {
    uint16_t Best = 0;
    for (uint8_t I = 0; I < Def->NumInputs; ++I) {
      uint16_t E =
          fpReturnElemSize(Defs, Def->Inputs[I], Depth + 1, ThroughMasks);
      if (E > Best)
        Best = E;
    }
    return Best;
  }
  return 0;
}

// Each byte of a bitwise result comes from those at its own place: where a
// comparison's mask selects one of two scalars (`andpd`, `andnpd`, `orpd`), or
// a scalar takes another's sign, the result is as wide as those scalars are.
static uint16_t
maskedFloatSize(const std::map<std::pair<int, int>, const MedOp *> &Defs,
                const MedOp &Bitwise, int Depth) {
  llvm::SmallVector<const MedOp *, 8> Pending{&Bitwise};
  llvm::SmallPtrSet<const MedOp *, 8> Seen{&Bitwise};
  uint16_t Widest = 0;
  while (!Pending.empty()) {
    const MedOp &Op = *Pending.pop_back_val();
    for (uint8_t I = 0; I < Op.NumInputs; ++I) {
      const MedVar &Input = Op.Inputs[I];
      const auto Def =
          Input.isConst() ? Defs.end() : Defs.find({Input.Id, Input.SSAVer});
      if (Def == Defs.end())
        continue;
      const MedOp *From = Def->second;
      if (!isBitwise(From->Opcode) && From->Opcode != NdOp::COPY)
        Widest = std::max(Widest, fpReturnElemSize(Defs, Input, Depth + 1,
                                                   /*ThroughMasks=*/false));
      else if (Seen.size() <
                   ::neverd::limits::ir::kMedTypePassMaskedFloatOperands &&
               Seen.insert(From).second)
        Pending.push_back(From);
    }
  }
  return Widest;
}

// A scalar floating-point value loaded straight into the FP return register
// with no FLOAT_* producer — a `switch` returning floating-point constants
// lowers to a rodata table the callee loads into XMM0/D0/S0 and returns (`COPY
// r,(zext)load`). Distinguished from NEON integer SIMD (which assembles the FP
// register's lanes through CONCAT): tracing stops at CONCAT so a vector
// lane-assembly chain (e.g. a vectorized byte kernel returning an int) is NOT
// mistaken for a scalar FP return.  Returns the scalar width (4 float / 8
// double) or 0.
static uint16_t
scalarFPLoadElemSize(const std::map<std::pair<int, int>, const MedOp *> &Defs,
                     const MedVar &V, int Depth) {
  if (Depth >
          ::neverd::limits::ir::kMedTypePassScalarFPLoadElemSizeDepthLimit ||
      V.Kind == MedVar::Const)
    return 0;
  auto It = Defs.find({V.Id, V.SSAVer});
  if (It == Defs.end())
    return 0;
  const MedOp *Def = It->second;
  if (Def->Opcode == NdOp::LOAD ||
      (aarch64AddressLoadMedShapeIsValid(*Def) &&
       isAArch64AddressVectorIntrinsic(
           static_cast<Intrinsic>(Def->Inputs[0].ConstVal))))
    return Def->Output.Size == 4 ? 4 : (Def->Output.Size == 8 ? 8 : 0);
  // A bare sub-register view (offset 0) / widen / copy of a scalar load; a
  // non-zero SUBBYTES offset or a CONCAT is vector-lane assembly — stop.
  bool ChainOp = Def->Opcode == NdOp::COPY || Def->Opcode == NdOp::INT_ZEXT ||
                 Def->Opcode == NdOp::INT_SEXT ||
                 (Def->Opcode == NdOp::SUBBYTES && Def->NumInputs >= 2 &&
                  Def->Inputs[1].isConst() && Def->Inputs[1].ConstVal == 0);
  if (ChainOp && Def->NumInputs >= 1)
    return scalarFPLoadElemSize(Defs, Def->Inputs[0], Depth + 1);
  return 0;
}

// Logical scalar width carried by an i386 x87 ST0 return.  The architectural
// carrier is always x86_fp80 (10 bytes), so a final FLOAT_FLOAT2FLOAT extension
// from float/double into ST0 must retain the source language width rather than
// typing every x87 return as double.
static uint16_t
x87ReturnElemSize(const std::map<std::pair<int, int>, const MedOp *> &Defs,
                  const MedVar &V, int Depth) {
  if (Depth > ::neverd::limits::ir::kMedTypePassX87ReturnElemSizeDepthLimit ||
      V.isConst())
    return 0;
  auto It = Defs.find({V.Id, V.SSAVer});
  if (It == Defs.end())
    return 0;
  const MedOp *Def = It->second;
  if ((Def->Opcode == NdOp::CALL || Def->Opcode == NdOp::INDIR_CALL) &&
      Def->Output.Size == 10 && Def->ScalarCallSignature &&
      Def->CalleeFloatReturnBytes == Def->ScalarCallSignature->ReturnBytes &&
      (Def->CalleeFloatReturnBytes == 4 || Def->CalleeFloatReturnBytes == 8))
    return Def->CalleeFloatReturnBytes;
  if (Def->Opcode == NdOp::FLOAT_FLOAT2FLOAT && Def->NumInputs >= 1 &&
      Def->Output.Size > 8 &&
      (Def->Inputs[0].Size == 4 || Def->Inputs[0].Size == 8))
    return Def->Inputs[0].Size;
  if ((Def->Opcode == NdOp::COPY || Def->Opcode == NdOp::SUBBYTES) &&
      Def->NumInputs >= 1)
    if (uint16_t Elem = x87ReturnElemSize(Defs, Def->Inputs[0], Depth + 1))
      return Elem;
  uint16_t Elem = fpReturnElemSize(Defs, V, 0);
  return Elem ? Elem : scalarFPLoadElemSize(Defs, V, 0);
}

// Unlike the legacy register-shape heuristic above, narrowing an explicitly
// normalized x87 return requires exact IEEE provenance. Raw byte slices,
// arithmetic and unresolved joins must keep all eighty architectural bits.
static uint16_t
exactX87SourceWidth(const std::map<std::pair<int, int>, const MedOp *> &Defs,
                    const MedVar &V, int Depth) {
  if (Depth > limits::ir::kMedTypePassX87ReturnElemSizeDepthLimit ||
      V.isConst() || V.Size != 10)
    return 0;
  const auto It = Defs.find({V.Id, V.SSAVer});
  if (It == Defs.end())
    return 0;
  const MedOp &Def = *It->second;
  if (Def.Output.Size != V.Size)
    return 0;
  if ((Def.Opcode == NdOp::CALL || Def.Opcode == NdOp::INDIR_CALL) &&
      Def.ScalarCallSignature && !Def.ScalarCallSignature->ReturnElements &&
      Def.CalleeFloatReturnBytes == Def.ScalarCallSignature->ReturnBytes &&
      (Def.CalleeFloatReturnBytes == 4 || Def.CalleeFloatReturnBytes == 8))
    return Def.CalleeFloatReturnBytes;
  if (Def.Opcode == NdOp::FLOAT_FLOAT2FLOAT && Def.NumInputs == 1 &&
      (Def.Inputs[0].Size == 4 || Def.Inputs[0].Size == 8))
    return Def.Inputs[0].Size;
  if ((Def.Opcode == NdOp::COPY && Def.NumInputs == 1) ||
      (Def.Opcode == NdOp::SUBBYTES && Def.NumInputs == 2 &&
       Def.Inputs[1].isConst() && Def.Inputs[1].ConstVal == 0))
    return exactX87SourceWidth(Defs, Def.Inputs[0], Depth + 1);
  return 0;
}

// LowIR represents `fstp st(0)` as a COPY between two SSA versions of the
// same physical x87 slot followed by a TOP rotation.  The COPY is a data
// identity used for stack bookkeeping, not a fresh floating-point return.
static bool isX87StackSelfCopy(const MedOp &Op, const TargetRegInfo &TRI) {
  return Op.Opcode == NdOp::COPY && Op.NumInputs >= 1 &&
         Op.Output.Kind == MedVar::Reg && TRI.isX87StackReg(Op.Output.RegOff) &&
         Op.Inputs[0].Kind == MedVar::Reg &&
         TRI.isX87StackReg(Op.Inputs[0].RegOff) &&
         Op.Inputs[0].RegOff == Op.Output.RegOff;
}

// The FP return register is written but neither an FP producer nor an FP load
// supplies its value -- a floating-point *constant* materialized as integer
// bits and moved into the FP register (a leaf `return 3.5;` at -O2 lowers to
// `movz xN,#imm; fmov d0,xN; ret`, lifted as `COPY D0 = const` plus the d->q
// widening `INT_ZEXT Q0 = const`).  Such a value carries no type provenance, so
// it is only treated as a scalar FP return once the caller has established that
// NO integer return register is written (the result is left solely in the FP
// register).  Returns the scalar element width (4 float / 8 double) for a
// scalar-shaped move into the FP register, or 0 for a vector-lane assembly
// (CONCAT) / wide write that the dedicated single-vector-return path must own.
static uint16_t fpReturnFallbackElem(const MedOp &Op) {
  // `fmov s0,wN` lifts to `COPY S0:4 = <int>`; a scalar d/s value widened to
  // the full q register models the same write as `INT_ZEXT Q0:16 = <scalar>`
  // (its input is the low-lane scalar).  Either way the element is the low-lane
  // width.
  if (Op.Opcode == NdOp::INT_ZEXT && Op.NumInputs >= 1 &&
      Op.Inputs[0].Size > 0 && Op.Inputs[0].Size <= 8)
    return Op.Inputs[0].Size <= 4 ? 4 : 8;
  if ((Op.Opcode == NdOp::COPY || Op.Opcode == NdOp::SUBBYTES) &&
      Op.Output.Size > 0 && Op.Output.Size <= 8)
    return Op.Output.Size <= 4 ? 4 : 8;
  return 0;
}

/// Explicit writes that disprove the POP-shaped register-restore heuristic.
/// Index memory accesses and their entry-stack offsets once; repeated views
/// of one load share the same answer. Unknown aliases/calls end a path rather
/// than supplying a guessed reaching value.
class ReturnStackWrites {
  struct Access {
    const MedOp *Op;
    size_t Position;
    std::optional<int64_t> Offset;
    uint16_t IntrinsicWriteBytes = 0;
  };
  struct LoadSite {
    size_t Block;
    Access Read;
  };
  const MedFunc &Func;
  const TargetRegInfo &TRI;
  const std::map<std::pair<int, int>, const MedOp *> &Defs;
  std::vector<std::vector<Access>> Writes;
  llvm::DenseMap<int, size_t> Blocks;
  llvm::DenseMap<const MedOp *, LoadSite> Loads;
  llvm::DenseMap<const MedOp *, bool> Computed;

  std::optional<uint64_t> entryReturnOffset(MedVar Value) const {
    uint64_t Offset = 0;
    const auto Bytes = Value.Size;
    for (int Depth = 0;
         Depth < limits::ir::kMedTypePassIsReturnRegRestoreDepthLimit;
         ++Depth) {
      if (Offset > TRI.PointerSize || Offset > Value.Size ||
          Bytes > Value.Size - Offset)
        return std::nullopt;
      if (Value.Kind == MedVar::Reg && Value.RegOff == TRI.IntReturnReg &&
          Value.SSAVer == 0 && Value.Size == TRI.PointerSize)
        return Offset;
      const auto It = Defs.find({Value.Id, Value.SSAVer});
      if (It == Defs.end())
        return std::nullopt;
      const auto &Op = *It->second;
      if (Op.Opcode == NdOp::COPY && Op.NumInputs == 1)
        Value = Op.Inputs[0];
      else if (Op.Opcode == NdOp::SUBBYTES && Op.NumInputs == 2 &&
               Op.Inputs[1].isConst() &&
               Op.Inputs[1].ConstVal <= TRI.PointerSize - Offset) {
        Offset += Op.Inputs[1].ConstVal;
        Value = Op.Inputs[0];
      } else
        return std::nullopt;
    }
    return std::nullopt;
  }

public:
  ReturnStackWrites(const MedFunc &Func, const TargetRegInfo &TRI,
                    const std::map<std::pair<int, int>, const MedOp *> &Defs)
      : Func(Func), TRI(TRI), Defs(Defs), Writes(Func.Blocks.size()) {
    std::vector<MedVar> Addresses;
    std::vector<std::pair<size_t, Access>> Accesses;
    for (size_t B = 0; B < Func.Blocks.size(); ++B) {
      const auto &Block = Func.Blocks[B];
      Blocks.try_emplace(Block.Id, B);
      for (size_t I = 0; I < Block.Ops.size(); ++I) {
        const auto &Op = Block.Ops[I];
        if (const auto *Address = safety::detail::memoryAddress(Op)) {
          Addresses.push_back(*Address);
          Accesses.push_back({B, {&Op, I, std::nullopt}});
        } else if (hasValidMedIntrinsicId(Op) &&
                   Op.Inputs[0].ConstVal ==
                       unsigned(Intrinsic::X86F16CStoreState) &&
                   x86FPStateShapeIsValid(Intrinsic::X86F16CStoreState,
                                          x86FPStateMedShape(Op))) {
          Addresses.push_back(Op.Inputs[1]);
          Accesses.push_back(
              {B,
               {&Op, I, std::nullopt,
                uint16_t(x86F16CStoreBytes(Op.Inputs[3].ConstVal))}});
        } else if (endsCallArgumentSetup(Op) ||
                   safety::detail::isStackMemoryWrite(Op.Opcode)) {
          Writes[B].push_back({&Op, I, std::nullopt});
        }
      }
    }
    const auto Offsets = entryStackOffsets(
        Func, Addresses, TRI.TheArch, BinaryFormat::Unknown, Func.EntryKind);
    for (size_t I = 0; I < Accesses.size(); ++I) {
      auto &[Block, Access] = Accesses[I];
      Access.Offset = Offsets[I];
      if (Access.Op->Opcode == NdOp::LOAD)
        Loads.try_emplace(Access.Op, LoadSite{Block, Access});
      else if (safety::detail::isStackMemoryWrite(Access.Op->Opcode) ||
               Access.IntrinsicWriteBytes)
        Writes[Block].push_back(Access);
    }
    for (auto &Block : Writes)
      std::sort(Block.begin(), Block.end(),
                [](const Access &A, const Access &B) {
                  return A.Position < B.Position;
                });
  }

  bool computed(const MedOp &Load) {
    if (const auto It = Computed.find(&Load); It != Computed.end())
      return It->second;
    auto Finish = [&](bool Result) {
      Computed.try_emplace(&Load, Result);
      return Result;
    };
    const auto Found = Loads.find(&Load);
    if (Found == Loads.end() || !Found->second.Read.Offset)
      return Finish(false);
    const auto &Site = Found->second;
    struct State {
      size_t Block, Before;
      llvm::SmallBitVector Bytes;
    };
    llvm::SmallVector<State, 4> Pending{
        {Site.Block, Site.Read.Position,
         llvm::SmallBitVector(Load.Output.Size, true)}};
    llvm::DenseMap<std::pair<size_t, size_t>, llvm::SmallBitVector> Seen;
    while (!Pending.empty()) {
      auto [B, Before, Remaining] = std::move(Pending.back());
      Pending.pop_back();
      const auto [Visited, New] = Seen.try_emplace({B, Before}, Remaining);
      if (!New) {
        Remaining.reset(Visited->second);
        Visited->second |= Remaining;
      }
      if (Remaining.none())
        continue;
      const auto &Stores = Writes[B];
      auto At = std::lower_bound(Stores.begin(), Stores.end(), Before,
                                 [](const Access &Access, size_t Position) {
                                   return Access.Position < Position;
                                 });
      bool Stopped = false;
      while (At != Stores.begin()) {
        const auto &Write = *--At;
        const auto &Op = *Write.Op;
        if (!Write.Offset ||
            (Op.Opcode != NdOp::STORE && !Write.IntrinsicWriteBytes) ||
            Op.MemoryOrdering != NdMemoryOrdering::None ||
            Op.MemoryAddressSpace != NdMemoryAddressSpace::Default) {
          Stopped = true;
          break;
        }
        const auto *Value = safety::detail::storedValue(Op);
        const auto Bytes = Value ? Value->Size : Write.IntrinsicWriteBytes;
        if (!Bytes) {
          Stopped = true;
          break;
        }
        if (!safety::detail::stackRangesOverlap(
                *Write.Offset, Bytes, *Site.Read.Offset, Load.Output.Size))
          continue;
        const auto ReadStart = uint64_t(*Site.Read.Offset);
        const auto WriteStart = uint64_t(*Write.Offset);
        const unsigned First =
            *Write.Offset > *Site.Read.Offset ? WriteStart - ReadStart : 0;
        const unsigned Source =
            *Write.Offset < *Site.Read.Offset ? ReadStart - WriteStart : 0;
        const unsigned End =
            First +
            std::min<unsigned>(Load.Output.Size - First, Bytes - Source);
        llvm::SmallBitVector Reached(Load.Output.Size);
        Reached.set(First, End);
        Reached &= Remaining;
        if (Reached.none())
          continue;
        const auto SavedOffset =
            Value ? entryReturnOffset(*Value) : std::nullopt;
        if (!SavedOffset || *SavedOffset + Source != First)
          return Finish(true);
        // A partial restore proves only its bytes. Older writes may still
        // supply the rest; each predecessor carries its own remaining mask.
        Remaining.reset(Reached);
        if (Remaining.none())
          break;
      }
      if (Stopped || Remaining.none() ||
          !Func.Blocks[B].ExceptionalPreds.empty())
        continue;
      for (int Pred : Func.Blocks[B].Preds) {
        const auto It = Blocks.find(Pred);
        if (It != Blocks.end())
          Pending.push_back(
              {It->second, Func.Blocks[It->second].Ops.size(), Remaining});
      }
    }
    return Finish(false);
  }
};

// True when \p Op writes the integer return register by restoring a value
// loaded from the stack pointer — an epilogue `pop` (e.g. restoring a PIC-base
// scratch register), not a computed return value.  Such a write must not mask a
// genuine floating-point return left in the FP return register. A reaching
// computed stack write disproves this shape-based restore heuristic (clang's
// i386 internal convention returns a double in XMM0; a rodata-using callee
// restores its PIC-base EAX with `pop eax` right before `ret`).
static bool isReturnRegRestore(
    const std::map<std::pair<int, int>, const MedOp *> &Defs,
    const MedBlock &Block, const MedOp &Op, const TargetRegInfo &TRI,
    llvm::function_ref<bool(const MedOp &)> HasComputedStackWrite) {
  auto isStackPtr = [&](MedVar A) {
    for (int D = 0; D < ::neverd::limits::ir::kMedTypePassIsStackPtrDLimit;
         ++D) {
      if (A.Kind == MedVar::Reg && A.RegOff == TRI.StackPointer)
        return true;
      auto It = Defs.find({A.Id, A.SSAVer});
      if (It == Defs.end())
        return false;
      const MedOp *D2 = It->second;
      if ((D2->Opcode == NdOp::COPY || D2->Opcode == NdOp::INT_ZEXT ||
           D2->Opcode == NdOp::INT_SEXT || D2->Opcode == NdOp::SUBBYTES) &&
          D2->NumInputs >= 1)
        A = D2->Inputs[0];
      else
        return false;
    }
    return false;
  };
  const MedOp *Cur = &Op;
  for (int Depth = 0;
       Depth < ::neverd::limits::ir::kMedTypePassIsReturnRegRestoreDepthLimit &&
       Cur;
       ++Depth) {
    if (Cur->Opcode == NdOp::LOAD) {
      if (Cur->NumInputs < 1)
        return false;
      const auto *LoadAddress = safety::detail::memoryAddress(*Cur);
      if (!LoadAddress || Cur->MemoryOrdering != NdMemoryOrdering::None)
        return false;
      const MedVar Address = *LoadAddress;
      if (isStackPtr(Address))
        return !HasComputedStackWrite(*Cur);

      // LowIR models `pop eax` as LOAD from the current derived SP followed by
      // `new_sp = address + pointer_size`.  The address can be a cross-op temp
      // rather than the physical SP register itself, especially after an i386
      // PIC thunk.  Require that exact stack advance before classifying the
      // integer-register write as a restore; an ordinary frame-slot load has no
      // such proof and remains a genuine integer result.
      auto isPopAdvance = [&](MedVar V) {
        for (int D = 0;
             D < ::neverd::limits::ir::kMedTypePassIsPopAdvanceDLimit; ++D) {
          auto It = Defs.find({V.Id, V.SSAVer});
          if (It == Defs.end())
            return false;
          const MedOp *Def = It->second;
          if (Def->Opcode == NdOp::INT_ADD && Def->NumInputs >= 2) {
            bool HasAddress = false;
            bool HasPointerSize = false;
            for (uint8_t I = 0; I < Def->NumInputs; ++I) {
              HasAddress |= Def->Inputs[I] == Address;
              HasPointerSize |= Def->Inputs[I].isConst() &&
                                Def->Inputs[I].ConstVal == TRI.PointerSize;
            }
            return HasAddress && HasPointerSize;
          }
          bool Forward =
              Def->Opcode == NdOp::COPY || Def->Opcode == NdOp::INT_ZEXT ||
              Def->Opcode == NdOp::INT_SEXT ||
              (Def->Opcode == NdOp::SUBBYTES && Def->NumInputs >= 2 &&
               Def->Inputs[1].isConst() && Def->Inputs[1].ConstVal == 0);
          if (!Forward || Def->NumInputs < 1)
            return false;
          V = Def->Inputs[0];
        }
        return false;
      };

      bool SawLoad = false;
      for (const MedOp &After : Block.Ops) {
        if (&After == Cur) {
          SawLoad = true;
          continue;
        }
        if (!SawLoad)
          continue;
        if (After.Opcode == NdOp::RETURN)
          break;
        if (After.Output.Kind == MedVar::Reg &&
            After.Output.RegOff == TRI.StackPointer &&
            isPopAdvance(After.Output))
          return !HasComputedStackWrite(*Cur);
      }
      return false;
    }
    if ((Cur->Opcode == NdOp::COPY || Cur->Opcode == NdOp::INT_ZEXT ||
         Cur->Opcode == NdOp::INT_SEXT || Cur->Opcode == NdOp::SUBBYTES) &&
        Cur->NumInputs >= 1) {
      auto It = Defs.find({Cur->Inputs[0].Id, Cur->Inputs[0].SSAVer});
      Cur = It != Defs.end() ? It->second : nullptr;
    } else {
      return false;
    }
  }
  return false;
}

// Effective width of a value reaching the integer return register.  A
// zero-extension into the return register types the result by its pre-extension
// width (a function returning `int` zero-extends EAX into RAX); a
// return-register PHI (a merged epilogue) by the widest of its arguments.  Used
// so an i64 result returned through a PHI is not mistyped narrow by a sibling
// `return 0` path's zero-extend (bug class #157c, int-return analogue of the
// FP-PHI handling).
//
// The result for a given value is a pure function of (V, Depth) — Defs/PhiDefs
// are const — so the \p Memo map caches each (Id,SSAVer,Depth) result.  Without
// it a merged epilogue whose return PHI fans into further PHIs re-expands each
// shared sub-PHI along every incoming path, which is exponential (the dominant
// serial cost of return-type inference on large binaries).  The memo makes the
// walk visit each node at most once per depth, and preserves the exact
// depth-cap semantics of the original (each node is keyed by its depth, so the
// cap still truncates every path at depth 8 identically).
static uint16_t
intRetEffWidthRec(const std::map<std::pair<int, int>, const MedOp *> &Defs,
                  const std::map<std::pair<int, int>, const PhiNode *> &PhiDefs,
                  const MedVar &V, int Depth,
                  std::map<std::tuple<int, int, int>, uint16_t> &Memo) {
  if (Depth > ::neverd::limits::ir::kMedTypePassIntRetEffWidthRecDepthLimit ||
      V.isConst())
    return V.Size;
  auto OpIt = Defs.find({V.Id, V.SSAVer});
  if (OpIt != Defs.end()) {
    const MedOp *D = OpIt->second;
    if (D->Opcode == NdOp::INT_ZEXT && D->NumInputs >= 1)
      return D->Inputs[0].Size;
    return D->Output.Size;
  }
  auto PhiIt = PhiDefs.find({V.Id, V.SSAVer});
  if (PhiIt != PhiDefs.end()) {
    std::tuple<int, int, int> Key{V.Id, V.SSAVer, Depth};
    if (auto M = Memo.find(Key); M != Memo.end())
      return M->second;
    uint16_t W = 0;
    for (const auto &A : PhiIt->second->Args) {
      uint16_t AW = intRetEffWidthRec(Defs, PhiDefs, A.second, Depth + 1, Memo);
      if (AW > W)
        W = AW;
    }
    uint16_t Result = W ? W : V.Size;
    Memo[Key] = Result;
    return Result;
  }
  return V.Size;
}

static uint16_t
intRetEffWidth(const std::map<std::pair<int, int>, const MedOp *> &Defs,
               const std::map<std::pair<int, int>, const PhiNode *> &PhiDefs,
               const MedVar &V, int Depth) {
  std::map<std::tuple<int, int, int>, uint16_t> Memo;
  return intRetEffWidthRec(Defs, PhiDefs, V, Depth, Memo);
}

/// Contiguous low bytes supplied by an incoming register parameter. A
/// four-byte FP parameter cannot define the upper half of an eight-byte view.
static uint16_t parameterRegisterPrefix(const MedFunc &Func, const MedVar &V) {
  uint16_t Prefix = 0;
  for (const MedVar &P : Func.Params)
    if ((P.Kind == MedVar::Param || P.Kind == MedVar::Reg) &&
        P.RegOff != kNoParamReg && P.RegOff <= V.RegOff &&
        V.RegOff - P.RegOff < P.Size)
      Prefix = std::max(Prefix, static_cast<uint16_t>(std::min<uint64_t>(
                                    V.Size, P.Size - (V.RegOff - P.RegOff))));
  return Prefix;
}

/// An x86 sub-register write merged into its wide register,
/// `Wide = (Old & ~LowMask) | Narrow` with Narrow zero above the low bytes
/// the mask clears: \c Low bytes come from Narrow and the rest from Old.
struct MergedLowWrite {
  uint16_t Low = 0;
  MedVar Old;
  MedVar Narrow;
};

/// \p D of \p Size bytes as such a write, or nullopt for any other
/// definition.
static std::optional<MergedLowWrite>
mergedLowWrite(const std::map<std::pair<int, int>, const MedOp *> &Defs,
               const MedOp &D, uint16_t Size) {
  if (D.Opcode != NdOp::INT_OR || D.NumInputs != 2 || Size == 0 || Size > 8)
    return std::nullopt;
  const uint64_t SizeMask =
      Size == 8 ? ~uint64_t{0} : (uint64_t{1} << (Size * 8)) - 1;
  for (unsigned KeepIdx = 0; KeepIdx != 2; ++KeepIdx) {
    const MedVar &Kept = D.Inputs[KeepIdx];
    const MedVar &Narrow = D.Inputs[1 - KeepIdx];
    auto AndIt = Defs.find({Kept.Id, Kept.SSAVer});
    if (Kept.isConst() || AndIt == Defs.end())
      continue;
    const MedOp &And = *AndIt->second;
    if (And.Opcode != NdOp::INT_AND || And.NumInputs != 2 ||
        !And.Inputs[1].isConst())
      continue;
    const uint64_t Cleared = ~And.Inputs[1].ConstVal & SizeMask;
    // The mask clears exactly the low 1, 2 or 4 bytes.
    uint16_t Low = 0;
    for (uint16_t Bytes : {1, 2, 4})
      if (Bytes < Size && Cleared == (uint64_t{1} << (Bytes * 8)) - 1)
        Low = Bytes;
    if (Low == 0)
      continue;
    // Narrow must not reach above those bytes.
    if (Narrow.isConst()) {
      if (Narrow.ConstVal & SizeMask & ~Cleared)
        continue;
    } else {
      auto ExtIt = Defs.find({Narrow.Id, Narrow.SSAVer});
      if (ExtIt == Defs.end() || ExtIt->second->Opcode != NdOp::INT_ZEXT ||
          ExtIt->second->NumInputs != 1 || ExtIt->second->Inputs[0].Size > Low)
        continue;
    }
    return MergedLowWrite{Low, And.Inputs[0], Narrow};
  }
  return std::nullopt;
}

/// The defined low bytes of an x86 sub-register write merged into its wide
/// register: the low bytes come from Narrow and the rest from Old, unless Old
/// is what a call left as its integer result (\p CallResult).  nullopt for
/// any other definition.
static std::optional<uint16_t>
definedMergedLowBytes(const std::map<std::pair<int, int>, const MedOp *> &Defs,
                      const MedOp &D, uint16_t Size,
                      llvm::function_ref<uint16_t(const MedVar &)> DefinedBytes,
                      llvm::function_ref<bool(const MedVar &)> CallResult) {
  const std::optional<MergedLowWrite> Merge = mergedLowWrite(Defs, D, Size);
  if (!Merge)
    return std::nullopt;
  const uint16_t NarrowDefined =
      Merge->Narrow.isConst()
          ? Merge->Low
          : std::min(DefinedBytes(Merge->Narrow), Merge->Low);
  if (NarrowDefined < Merge->Low || CallResult(Merge->Old))
    return NarrowDefined;
  const uint16_t OldDefined = DefinedBytes(Merge->Old);
  return OldDefined > Merge->Low ? std::min(OldDefined, Size) : Merge->Low;
}

/// Scalar bytes declared by a call that actually writes the FP return bank.
static uint16_t
declaredFloatCallBytes(const MedOp &Op, const TargetRegInfo &TRI,
                       const std::map<va_t, uint16_t> *FloatReturns) {
  if ((Op.Opcode != NdOp::CALL && Op.Opcode != NdOp::INDIR_CALL) ||
      Op.Output.Kind != MedVar::Reg || Op.Output.RegOff != TRI.FPReturnReg)
    return 0;
  uint16_t Width = Op.CalleeFloatReturnBytes;
  if (!Width && FloatReturns && Op.NumInputs && Op.Inputs[0].isConst())
    if (const auto F = FloatReturns->find(Op.Inputs[0].ConstVal);
        F != FloatReturns->end())
      Width = F->second;
  return Width <= Op.Output.Size ? Width : uint16_t{0};
}

/// Defined low bytes through register views and merges. Start at full width
/// and propagate losses to a fixed point: caching a provisional DFS answer
/// inside a PHI cycle can otherwise hide an undefined arm from a later return.
/// Arithmetic and loads retain their ordinary result widths; this tracks
/// incoming and call-clobbered bytes, not general value/poison analysis.
///
/// A value's answer reads only the values it is computed from, so a query
/// solves just those its answer reaches that no earlier query solved: the
/// greatest fixed point of such a closed set is the whole function's there.
class DefinedLowBytes {
  using Key = std::pair<int, int>;
  const MedFunc &Func;
  const std::map<Key, const MedOp *> &Defs;
  const std::map<Key, const PhiNode *> &Phis;
  /// Each value's last clobber, which evaluate reads.
  std::map<Key, const MedCallClobber *> Clobbers;
  /// The values an operation defines beside its output (MedOp::
  /// IntrinsicOutputs), each whole: the pointers a `rep movsq` leaves in RSI
  /// and RDI are as defined as any result.
  std::set<Key> SecondaryOutputs;
  /// The values earlier queries solved.
  mutable std::map<Key, uint16_t> Bytes;
  /// The values being solved, and those a step of that solve read that it
  /// does not hold (solve).
  mutable std::map<Key, uint16_t> *Solving = nullptr;
  mutable std::set<Key> *Unsolved = nullptr;
  const TargetRegInfo &TRI;
  const std::map<va_t, uint16_t> *FloatReturns;
  const std::map<va_t, uint16_t> *IntegerReturns;

  /// The value \p K names in the solve: its last clobber's, else its PHI's,
  /// else its definition's output; null where none defines it.
  const MedVar *valueOf(const Key &K) const {
    if (const auto C = Clobbers.find(K); C != Clobbers.end())
      return &C->second->Value;
    if (const auto P = Phis.find(K); P != Phis.end())
      return &P->second->Output;
    if (const auto D = Defs.find(K); D != Defs.end())
      return &D->second->Output;
    return nullptr;
  }

  /// Calls \p Each with every value \p K's answer reads (evaluate): its
  /// last clobber's preserved input, else its PHI's arguments, else the
  /// inputs of the view or merge that defines it and the wide value behind
  /// an OR's AND mask.  Other definitions keep their width without a read.
  template <typename EachFn>
  void forEachInput(const Key &K, EachFn Each) const {
    const auto Input = [&](const MedVar &V) {
      if (!V.isConst() && V.Kind != MedVar::Unspecified)
        Each(Key{V.Id, V.SSAVer});
    };
    if (const auto C = Clobbers.find(K); C != Clobbers.end()) {
      Input(C->second->PreservedInput);
      return;
    }
    if (const auto P = Phis.find(K); P != Phis.end()) {
      for (const auto &[Pred, Arg] : P->second->Args)
        Input(Arg);
      if (P->second->ExceptionalEntry)
        Input(*P->second->ExceptionalEntry);
      return;
    }
    const auto D = Defs.find(K);
    if (D == Defs.end())
      return;
    const MedOp &Op = *D->second;
    switch (Op.Opcode) {
    case NdOp::COPY:
    case NdOp::INT_ZEXT:
    case NdOp::SUBBYTES:
      if (Op.NumInputs)
        Input(Op.Inputs[0]);
      break;
    case NdOp::CONCAT:
    case NdOp::SELECT:
    case NdOp::INT_AND:
    case NdOp::INT_XOR:
      for (uint8_t I = 0; I != Op.NumInputs; ++I)
        Input(Op.Inputs[I]);
      break;
    case NdOp::INT_OR:
      for (uint8_t I = 0; I != Op.NumInputs; ++I)
        Input(Op.Inputs[I]);
      // A partial register write observes the original wide value behind
      // its AND mask (definedMergedLowBytes).
      if (Op.NumInputs == 2)
        for (const MedVar &Masked : {Op.Inputs[0], Op.Inputs[1]})
          if (!Masked.isConst())
            if (const auto Mask = Defs.find({Masked.Id, Masked.SSAVer});
                Mask != Defs.end() && Mask->second->Opcode == NdOp::INT_AND &&
                Mask->second->NumInputs == 2)
              Input(Mask->second->Inputs[0]);
      break;
    default:
      break;
    }
  }

  /// Solves \p Root and the values its answer reads that no earlier query
  /// solved, each from its full width to the fixed point.  A read outside
  /// that set joins it, and the set is solved again from full widths.
  void solve(const Key &Root) const {
    std::set<Key> Members;
    const auto Widen = [&](std::vector<Key> Stack) {
      while (!Stack.empty()) {
        const Key K = Stack.back();
        Stack.pop_back();
        if (Bytes.count(K) || !valueOf(K) || !Members.insert(K).second)
          continue;
        forEachInput(K, [&](const Key &Input) { Stack.push_back(Input); });
      }
    };
    Widen({Root});
    while (!Members.empty()) {
      std::map<Key, uint16_t> Current;
      std::map<Key, std::vector<Key>> Users;
      for (const Key &K : Members) {
        Current[K] = valueOf(K)->Size;
        forEachInput(K, [&](const Key &Input) {
          if (Members.count(Input))
            Users[Input].push_back(K);
        });
      }
      std::set<Key> Read;
      Solving = &Current;
      Unsolved = &Read;
      std::deque<Key> Work(Members.begin(), Members.end());
      std::set<Key> Pending = Members;
      while (!Work.empty()) {
        const Key K = Work.front();
        Work.pop_front();
        Pending.erase(K);
        const uint16_t Next = evaluate(*valueOf(K));
        if (Next >= Current.at(K))
          continue;
        Current[K] = Next;
        if (const auto U = Users.find(K); U != Users.end())
          for (const Key &User : U->second)
            if (Pending.insert(User).second)
              Work.push_back(User);
      }
      Solving = nullptr;
      Unsolved = nullptr;
      if (Read.empty()) {
        Bytes.merge(Current);
        return;
      }
      Widen(std::vector<Key>(Read.begin(), Read.end()));
    }
  }

  /// Whether \p V is what a call left as its integer result, or bytes of
  /// it, on every path: the upper bytes a write of the low ones keeps after
  /// `call g; mov al, 1; ret` do not by themselves establish a wide result.
  bool callResult(const MedVar &V) const {
    // An observed wide result has a separate proof in evaluate. Let the
    // ordinary byte transfers carry those known widths through the merge.
    if (IntegerReturns)
      return false;
    std::set<Key> Seen;
    std::vector<MedVar> Work{V};
    bool Called = false;
    while (!Work.empty()) {
      const MedVar Value = Work.back();
      Work.pop_back();
      if (Value.isConst() || Value.Kind == MedVar::Unspecified)
        return false;
      const Key K{Value.Id, Value.SSAVer};
      if (!Seen.insert(K).second)
        continue;
      if (Seen.size() > ::neverd::limits::ir::kMedTypeCallResultValues)
        return false;
      if (const auto P = Phis.find(K); P != Phis.end()) {
        if (P->second->ExceptionalEntry)
          return false;
        for (const auto &[Pred, Arg] : P->second->Args)
          Work.push_back(Arg);
        continue;
      }
      const auto D = Defs.find(K);
      if (D == Defs.end())
        return false;
      const MedOp &Op = *D->second;
      if (Op.Opcode == NdOp::CALL || Op.Opcode == NdOp::INDIR_CALL) {
        if (Op.Output.Kind != MedVar::Reg ||
            Op.Output.RegOff != TRI.IntReturnReg)
          return false;
        Called = true;
        continue;
      }
      if ((Op.Opcode != NdOp::COPY && Op.Opcode != NdOp::SUBBYTES) ||
          !Op.NumInputs)
        return false;
      Work.push_back(Op.Inputs[0]);
    }
    // A cycle that reaches no call, as the entry value's copy of itself, is
    // no result.
    return Called;
  }

  // A zero extension makes a dynamic mask. A 32-bit register write on
  // x86-64 also extends into its 64-bit parent, read back as its low view.
  // Peel that view once; every extension then strictly decreases the width.
  bool clearsAbove(const MedVar &V, uint16_t Low) const {
    auto Definition = [&](const MedVar &Part) -> const MedOp * {
      if (Part.isConst() || Part.Kind == MedVar::Unspecified)
        return nullptr;
      const Key K{Part.Id, Part.SSAVer};
      const auto D = Defs.find(K);
      // A parameter index can coincide with the ID of a temporary.
      if (D == Defs.end() || D->second->Dead ||
          D->second->Output.Kind != Part.Kind ||
          D->second->Output.Size != Part.Size || Clobbers.count(K) ||
          Phis.count(K))
        return nullptr;
      return D->second;
    };
    const MedOp *Op = Definition(V);
    if (Op && Op->Opcode == NdOp::SUBBYTES && Op->NumInputs == 2 &&
        Op->Inputs[1].isConst() && !Op->Inputs[1].ConstVal &&
        Op->Inputs[0].Size > V.Size)
      Op = Definition(Op->Inputs[0]);
    // After `xor eax, eax; ...; sete al` the kept high bytes can fold to
    // COPY 0, leaving OR(0, zext(byte)). Only a full-width scalar zero is
    // transparent: a write to AX alone does not clear the rest of EAX.
    if (Op && Op->Opcode == NdOp::INT_OR && Op->NumInputs == 2 &&
        Op->Inputs[0].Size == Op->Output.Size &&
        Op->Inputs[1].Size == Op->Output.Size) {
      const auto Zero = [&](const MedVar &Part) {
        const MedVar *C = &Part;
        if (const MedOp *D = Definition(Part); D && D->Opcode == NdOp::COPY &&
                                               D->NumInputs == 1 &&
                                               D->Inputs[0].Size == Part.Size)
          C = &D->Inputs[0];
        return C->isConst() &&
               C->Provenance == ConstantAddressProvenance::Scalar &&
               C->ConstVal == 0;
      };
      if (Zero(Op->Inputs[0]))
        Op = Definition(Op->Inputs[1]);
      else if (Zero(Op->Inputs[1]))
        Op = Definition(Op->Inputs[0]);
    }
    while (Op && Op->Opcode == NdOp::INT_ZEXT && Op->NumInputs == 1 &&
           Op->Inputs[0].Size && Op->Inputs[0].Size < Op->Output.Size) {
      if (Op->Inputs[0].Size <= Low)
        return true;
      Op = Definition(Op->Inputs[0]);
    }
    return false;
  }

  uint16_t evaluate(const MedVar &Value) const {
    const Key K{Value.Id, Value.SSAVer};
    if (const auto C = Clobbers.find(K); C != Clobbers.end())
      return std::min(C->second->PreservedPrefixSize,
                      (*this)(C->second->PreservedInput));
    if (const auto P = Phis.find(K); P != Phis.end()) {
      if (IntegerReturns && P->second->Args.empty())
        return 0;
      uint16_t Result = Value.Size;
      for (const auto &[Pred, Input] : P->second->Args)
        Result = std::min(Result, (*this)(Input));
      if (P->second->ExceptionalEntry)
        Result = std::min(Result, (*this)(*P->second->ExceptionalEntry));
      return Result;
    }
    const auto It = Defs.find(K);
    if (It == Defs.end())
      return 0;
    const MedOp &Op = *It->second;
    if (IntegerReturns && Op.Dead)
      return 0;
    if (IntegerReturns &&
        (Op.Opcode == NdOp::CALL || Op.Opcode == NdOp::INDIR_CALL)) {
      if (Op.Opcode != NdOp::CALL || !Op.NumInputs || !Op.Inputs[0].isConst() ||
          Op.Output.Kind != MedVar::Reg ||
          Op.Output.RegOff != TRI.IntReturnReg || Op.SourceCallHint ||
          Op.ScalarCallSignature || Op.CalleeFloatReturnBytes ||
          Op.RegisterContract != CallRegisterContract::Platform)
        return 0;
      const auto Found = IntegerReturns->find(Op.Inputs[0].ConstVal);
      return Found == IntegerReturns->end()
                 ? 0
                 : std::min(Value.Size, Found->second);
    }
    if (mipsScalarMedShapeIsValid(Op) &&
        static_cast<Intrinsic>(Op.Inputs[0].ConstVal) ==
            Intrinsic::MIPSUnpredictable)
      return 0;
    if (const uint16_t Width = declaredFloatCallBytes(Op, TRI, FloatReturns))
      return Width;
    if (Op.Opcode == NdOp::COPY && Op.NumInputs == 1 &&
        Op.Inputs[0].Size == Value.Size)
      return (*this)(Op.Inputs[0]);
    if (Op.Opcode == NdOp::INT_ZEXT && Op.NumInputs == 1 &&
        Op.Inputs[0].Size < Value.Size) {
      const uint16_t Low = (*this)(Op.Inputs[0]);
      return Low < Op.Inputs[0].Size ? Low : Value.Size;
    }
    if (Op.Opcode == NdOp::CONCAT && Op.NumInputs == 2 &&
        Op.Inputs[0].Size + Op.Inputs[1].Size == Value.Size) {
      const uint16_t Low = (*this)(Op.Inputs[1]);
      return Low < Op.Inputs[1].Size || callResult(Op.Inputs[0])
                 ? Low
                 : Low + (*this)(Op.Inputs[0]);
    }
    if (Op.Opcode == NdOp::SUBBYTES && Op.NumInputs == 2 &&
        Op.Inputs[1].isConst()) {
      const uint16_t Input = (*this)(Op.Inputs[0]);
      const uint64_t Offset = Op.Inputs[1].ConstVal;
      return Input > Offset ? static_cast<uint16_t>(std::min<uint64_t>(
                                  Input - Offset, Value.Size))
                            : 0;
    }
    if (Op.Opcode == NdOp::SELECT && Op.NumInputs == 3)
      return std::min((*this)(Op.Inputs[1]), (*this)(Op.Inputs[2]));
    if (const auto Merged = definedMergedLowBytes(
            Defs, Op, Value.Size, [&](const MedVar &V) { return (*this)(V); },
            [&](const MedVar &V) { return callResult(V); }))
      return *Merged;
    // A bitwise operation computes each byte from the same byte of its
    // operands: its low bytes are defined as far as both of theirs are.
    // `sete al; setnp cl; and eax, ecx` joins two bytes written over what
    // the registers held, and defines one byte, not four.  A mask that
    // clears every byte above an operand's defined ones defines those too.
    if ((Op.Opcode == NdOp::INT_AND || Op.Opcode == NdOp::INT_OR ||
         Op.Opcode == NdOp::INT_XOR) &&
        Op.NumInputs == 2 && Op.Inputs[0].Size == Value.Size &&
        Op.Inputs[1].Size == Value.Size && Value.Size <= 8) {
      const MedVar &A = Op.Inputs[0], &B = Op.Inputs[1];
      // A value XORed with itself is zero, whatever it held.
      if (Op.Opcode == NdOp::INT_XOR && !A.isConst() && A == B)
        return Value.Size;
      if (!A.isConst() && !B.isConst()) {
        const uint16_t Left = (*this)(A), Right = (*this)(B);
        const uint16_t Low = std::min(Left, Right);
        if (Op.Opcode == NdOp::INT_AND && Low && Low < Value.Size &&
            ((Left == Value.Size && clearsAbove(A, Low)) ||
             (Right == Value.Size && clearsAbove(B, Low))))
          return Value.Size;
        return Low;
      }
      if (A.isConst() != B.isConst()) {
        const MedVar &Read = A.isConst() ? B : A;
        const uint64_t Mask = (A.isConst() ? A : B).ConstVal;
        const uint16_t Low = (*this)(Read);
        if (Low >= Value.Size)
          return Value.Size;
        const uint64_t Above =
            Low >= 8
                ? 0
                : (~uint64_t{0} << (Low * 8)) &
                      (Value.Size == 8 ? ~uint64_t{0}
                                       : (uint64_t{1} << (Value.Size * 8)) - 1);
        return Op.Opcode == NdOp::INT_AND && (Mask & Above) == 0 ? Value.Size
                                                                 : Low;
      }
    }
    // The ordinary type pass takes a computation at its result width.
    // A wider caller contract needs an actual proof through its operands.
    return IntegerReturns ? 0 : Value.Size;
  }

public:
  DefinedLowBytes(const MedFunc &Func, const std::map<Key, const MedOp *> &Defs,
                  const std::map<Key, const PhiNode *> &Phis,
                  const TargetRegInfo &TRI,
                  const std::map<va_t, uint16_t> *FloatReturns,
                  const std::map<va_t, uint16_t> *IntegerReturns = nullptr)
      : Func(Func), Defs(Defs), Phis(Phis), TRI(TRI),
        FloatReturns(FloatReturns), IntegerReturns(IntegerReturns) {
    for (const MedCallClobber &Clobber : Func.CallClobbers)
      Clobbers[{Clobber.Value.Id, Clobber.Value.SSAVer}] = &Clobber;
    for (const MedBlock &Block : Func.Blocks)
      for (const MedOp &Op : Block.Ops)
        for (const MedVar &Output : Op.IntrinsicOutputs)
          if (Output.Size)
            SecondaryOutputs.insert({Output.Id, Output.SSAVer});
  }

  uint16_t operator()(const MedVar &V) const {
    if (V.isConst() || V.Kind == MedVar::Param)
      return V.Size;
    if (V.Kind == MedVar::Unspecified)
      return 0;
    const Key K{V.Id, V.SSAVer};
    if (IntegerReturns)
      if (const auto *Def = valueOf(K); Def && Def->Kind != V.Kind)
        return 0;
    if (V.Kind == MedVar::Reg && V.SSAVer == 0 && !Phis.count(K)) {
      const auto Op = Defs.find(K);
      const bool EntryCopy =
          Op != Defs.end() && Op->second->Opcode == NdOp::COPY &&
          Op->second->NumInputs == 1 &&
          Op->second->Inputs[0].Kind == MedVar::Reg &&
          Op->second->Inputs[0].Id == V.Id && Op->second->Inputs[0].SSAVer == 0;
      if (Op == Defs.end() || EntryCopy)
        return parameterRegisterPrefix(Func, V);
    }
    if (!valueOf(K) && SecondaryOutputs.count(K))
      return V.Size;
    if (const auto It = Bytes.find(K); It != Bytes.end())
      return std::min(V.Size, It->second);
    if (Solving) {
      if (const auto It = Solving->find(K); It != Solving->end())
        return std::min(V.Size, It->second);
      // A value the solve does not hold yet: it joins the set (solve).
      if (valueOf(K))
        Unsolved->insert(K);
      return 0;
    }
    if (!valueOf(K))
      return 0;
    solve(K);
    const auto It = Bytes.find(K);
    return It == Bytes.end() ? 0 : std::min(V.Size, It->second);
  }
};

uint16_t
definedIntegerResultBytes(const MedFunc &Func, Arch TheArch,
                          llvm::ArrayRef<MedVar> Exits,
                          const std::map<va_t, uint16_t> &CalleeBytes) {
  if (Func.SkippedSSA || Exits.empty())
    return 0;
  using Key = std::pair<int, int>;
  std::map<Key, const MedOp *> Defs;
  std::map<Key, const PhiNode *> Phis;
  std::set<Key> Ambiguous;
  for (const auto &Block : Func.Blocks) {
    for (const auto &Op : Block.Ops)
      if (Op.Output.Size &&
          !Defs.emplace(Key{Op.Output.Id, Op.Output.SSAVer}, &Op).second)
        Ambiguous.emplace(Op.Output.Id, Op.Output.SSAVer);
    for (const auto &Phi : Block.Phis)
      if (Phi.Output.Size &&
          !Phis.emplace(Key{Phi.Output.Id, Phi.Output.SSAVer}, &Phi).second)
        return 0;
  }
  // A flag and a temporary for the same test can share a key. Neither
  // supplies a known value, but a separate return PHI can still do so.
  for (const auto &K : Ambiguous)
    Defs.erase(K);
  for (const auto &[K, Phi] : Phis)
    if (Defs.contains(K) || Ambiguous.contains(K))
      return 0;
  const auto &TRI = getTargetRegInfo(TheArch);
  DefinedLowBytes Defined(Func, Defs, Phis, TRI, nullptr, &CalleeBytes);
  uint16_t Bytes = TRI.FullRegWidth;
  for (const auto &Value : Exits)
    Bytes = std::min(Bytes, Defined(Value));
  return Bytes;
}

/// The width of the floating member \p Slice takes whole from a record a call
/// returns in registers (MedOp::RegisterReturnFields), or 0.
static uint16_t floatingRecordMemberBytes(
    const std::map<std::pair<int, int>, const MedOp *> &Defs,
    const MedOp &Slice) {
  if (Slice.Opcode != NdOp::SUBBYTES || Slice.NumInputs != 2 ||
      !Slice.Inputs[1].isConst())
    return 0;
  const auto Record = Defs.find({Slice.Inputs[0].Id, Slice.Inputs[0].SSAVer});
  if (Record == Defs.end() || !Record->second->RegisterReturnFields)
    return 0;
  uint64_t Packed = 0;
  for (const MedReturnReg &Member : *Record->second->RegisterReturnFields) {
    const uint16_t Bytes = Member.Size ? Member.Size : 8;
    if (Packed == Slice.Inputs[1].ConstVal)
      return Member.IsFP && Slice.Output.Size == Bytes ? Bytes : 0;
    Packed += Bytes;
  }
  return 0;
}

/// The width of the scalar \p Func leaves in the vector return register at
/// every return, as its body puts it there: a floating value, a scalar
/// load, a floating call's result or a floating member of a call's record, a
/// scalar moved into the register's low lane, or one negated or made absolute
/// by a mask; a constant's bits fit either width.  0 where a return holds
/// what the function was entered with, what a callee or an intrinsic left, or
/// anything else, and where the returns disagree.  A register no PHI merges
/// where paths join holds one value on every one of them, so the walk back
/// from a return follows any predecessor.
template <typename FloatWidthFn, typename DefinedBytesFn>
static uint16_t scalarLeftAtEveryReturn(
    const MedFunc &Func, const TargetRegInfo &TRI, Arch TheArch,
    const std::map<std::pair<int, int>, const MedOp *> &Defs,
    const std::map<std::pair<int, int>, const PhiNode *> &PhiDefs,
    const std::map<va_t, uint16_t> *CalleeFloatReturns,
    FloatWidthFn &&FloatWidth, DefinedBytesFn &&DefinedBytes) {
  constexpr uint16_t AnyWidth = 0xFFFF;
  const uint64_t Register = TRI.FPReturnReg;
  const auto Writes = [&](const MedVar &Value) {
    return Value.Kind == MedVar::Reg && Value.Size && Value.RegOff == Register;
  };
  std::map<int, const MedBlock *> ById;
  for (const MedBlock &Block : Func.Blocks)
    ById.emplace(Block.Id, &Block);
  // The value the register holds before op \p Index of \p Start.
  const auto Reaching = [&](const MedBlock &Start,
                            size_t Index) -> std::optional<MedVar> {
    std::set<int> Visited;
    const MedBlock *Current = &Start;
    size_t End = Index;
    while (Current && Visited.insert(Current->Id).second) {
      for (size_t I = End; I-- > 0;) {
        const MedOp &Op = Current->Ops[I];
        if (Writes(Op.Output))
          return Op.Output;
        if (llvm::any_of(Op.IntrinsicOutputs, Writes) ||
            ((Op.Opcode == NdOp::CALL || Op.Opcode == NdOp::INDIR_CALL) &&
             !callPreservesRegisterBytes(TheArch, Op.CallPreservedGPRs,
                                         Register, sizeof(double))))
          return std::nullopt;
      }
      for (const PhiNode &Phi : Current->Phis)
        if (Writes(Phi.Output))
          return Phi.ExceptionalEntry ? std::nullopt
                                      : std::optional<MedVar>(Phi.Output);
      if (Current->Preds.empty() || !Current->ExceptionalPreds.empty())
        return std::nullopt;
      const auto Pred = ById.find(Current->Preds.front());
      Current = Pred == ById.end() ? nullptr : Pred->second;
      End = Current ? Current->Ops.size() : 0;
    }
    return std::nullopt;
  };
  std::function<uint16_t(const MedVar &, int)> Width =
      [&](const MedVar &Value, int Depth) -> uint16_t {
    if (Value.isConst())
      return AnyWidth;
    if (Depth > ::neverd::limits::ir::kMedTypePassScalarLeftDepthLimit)
      return 0;
    const std::pair<int, int> Key{Value.Id, Value.SSAVer};
    if (const auto Phi = PhiDefs.find(Key); Phi != PhiDefs.end()) {
      if (Phi->second->ExceptionalEntry || Phi->second->Args.empty())
        return 0;
      uint16_t Joined = AnyWidth;
      for (const auto &[Pred, Arm] : Phi->second->Args) {
        (void)Pred;
        const uint16_t Bytes = Width(Arm, Depth + 1);
        if (!Bytes ||
            (Bytes != AnyWidth && Joined != AnyWidth && Bytes != Joined))
          return 0;
        if (Bytes != AnyWidth)
          Joined = Bytes;
      }
      return Joined;
    }
    if (const uint16_t Bytes = FloatWidth(Value))
      return Bytes;
    if (const uint16_t Bytes = scalarFPLoadElemSize(Defs, Value, 0))
      return Bytes;
    const auto Def = Defs.find(Key);
    if (Def == Defs.end())
      return 0;
    const MedOp &Op = *Def->second;
    if (Op.Opcode == NdOp::CALL || Op.Opcode == NdOp::INDIR_CALL)
      return declaredFloatCallBytes(Op, TRI, CalleeFloatReturns);
    // `xorpd` with a sign mask negates the scalar and `andpd` with one takes
    // its magnitude; `xorps %xmm0, %xmm0` makes a zero.
    if ((Op.Opcode == NdOp::INT_XOR || Op.Opcode == NdOp::INT_AND ||
         Op.Opcode == NdOp::INT_OR) &&
        Op.NumInputs == 2) {
      if (Op.Inputs[0] == Op.Inputs[1])
        return Op.Opcode == NdOp::INT_XOR ? AnyWidth
                                          : Width(Op.Inputs[0], Depth + 1);
      for (const MedVar &Input : {Op.Inputs[0], Op.Inputs[1]})
        if (const uint16_t Bytes = Width(Input, Depth + 1);
            Bytes == sizeof(float) || Bytes == sizeof(double))
          return Bytes;
      return 0;
    }
    if (const uint16_t Bytes = floatingRecordMemberBytes(Defs, Op))
      return Bytes;
    if (Op.NumInputs != 1)
      return 0;
    if (Op.Opcode == NdOp::COPY && Op.Inputs[0].Size == Op.Output.Size)
      return Width(Op.Inputs[0], Depth + 1);
    // `movq %rsi, %xmm0`: the scalar's bits in the low lane, the rest zero.
    if (Op.Opcode == NdOp::INT_ZEXT && (Op.Inputs[0].Size == sizeof(float) ||
                                        Op.Inputs[0].Size == sizeof(double)))
      return Op.Inputs[0].isConst() ? AnyWidth : Op.Inputs[0].Size;
    return 0;
  };
  uint16_t Result = AnyWidth;
  bool Returns = false;
  for (const MedBlock &Block : Func.Blocks)
    for (size_t I = 0; I < Block.Ops.size(); ++I) {
      if (Block.Ops[I].Opcode != NdOp::RETURN)
        continue;
      Returns = true;
      const std::optional<MedVar> Value = Reaching(Block, I);
      if (!Value)
        return 0;
      const uint16_t Bytes = Width(*Value, 0);
      if (Bytes == AnyWidth)
        continue;
      if ((Bytes != sizeof(float) && Bytes != sizeof(double)) ||
          (Result != AnyWidth && Bytes != Result) ||
          DefinedBytes(*Value) < Bytes)
        return 0;
      Result = Bytes;
    }
  if (!Returns)
    return 0;
  return Result == AnyWidth ? uint16_t{sizeof(double)} : Result;
}

using ValueKey = std::pair<int, int>;

// A declared floating call can reach a shared return through register
// views and several PHIs. Index those transparent uses once: looking only
// in the return block loses strtof/strtod results selected against zero.
static std::map<ValueKey, uint16_t>
forwardedFloatWidths(const MedFunc &Func, const TargetRegInfo &TRI,
                     const std::map<va_t, uint16_t> *CalleeFloatReturns) {
  std::map<ValueKey, uint16_t> ForwardedFloat;
  std::map<ValueKey, std::vector<std::pair<ValueKey, uint16_t>>> FloatUsers;
  std::vector<ValueKey> FloatWork;
  auto FloatUse = [&](const MedVar &Output, const MedVar &Input) {
    if (!Output.Size || Input.isConst() || Input.Kind == MedVar::Unspecified)
      return;
    FloatUsers[{Input.Id, Input.SSAVer}].push_back(
        {{Output.Id, Output.SSAVer}, std::min(Output.Size, Input.Size)});
  };
  for (const auto &Block : Func.Blocks) {
    for (const auto &Phi : Block.Phis)
      for (const auto &[Pred, Input] : Phi.Args)
        FloatUse(Phi.Output, Input);
    for (const auto &Op : Block.Ops) {
      const uint16_t Produced = floatProducerBytes(Op);
      const uint16_t Width =
          Produced ? Produced
                   : declaredFloatCallBytes(Op, TRI, CalleeFloatReturns);
      if (Width && Width <= Op.Output.Size) {
        const ValueKey Key{Op.Output.Id, Op.Output.SSAVer};
        ForwardedFloat[Key] = Width;
        FloatWork.push_back(Key);
      }
      if ((Op.Opcode == NdOp::COPY || Op.Opcode == NdOp::INT_ZEXT) &&
          Op.NumInputs == 1)
        FloatUse(Op.Output, Op.Inputs[0]);
      else if (Op.Opcode == NdOp::SUBBYTES && Op.NumInputs == 2 &&
               Op.Inputs[1].isConst() && Op.Inputs[1].ConstVal == 0)
        FloatUse(Op.Output, Op.Inputs[0]);
      else if (Op.Opcode == NdOp::CONCAT && Op.NumInputs == 2)
        FloatUse(Op.Output, Op.Inputs[1]);
      else if (Op.Opcode == NdOp::SELECT && Op.NumInputs == 3) {
        FloatUse(Op.Output, Op.Inputs[1]);
        FloatUse(Op.Output, Op.Inputs[2]);
      }
    }
  }
  for (size_t I = 0; I != FloatWork.size(); ++I) {
    const ValueKey Key = FloatWork[I];
    const uint16_t Width = ForwardedFloat.at(Key);
    if (const auto Readers = FloatUsers.find(Key); Readers != FloatUsers.end())
      for (const auto &[User, Bytes] : Readers->second)
        if (Width <= Bytes && ForwardedFloat[User] < Width) {
          ForwardedFloat[User] = Width;
          FloatWork.push_back(User);
        }
  }
  return ForwardedFloat;
}

// The value \p V is a view of: through copies, extensions and the low
// slice of a wider register.
static ValueKey viewRoot(MedVar V,
                         const std::map<ValueKey, const MedOp *> &Defs) {
  for (int D = 0;
       D < ::neverd::limits::ir::kMedTypePassViewRootDLimit && !V.isConst();
       ++D) {
    const auto It = Defs.find({V.Id, V.SSAVer});
    if (It == Defs.end())
      break;
    const MedOp &Op = *It->second;
    const bool View = (Op.Opcode == NdOp::COPY || Op.Opcode == NdOp::INT_ZEXT ||
                       Op.Opcode == NdOp::INT_SEXT) &&
                      Op.NumInputs == 1;
    const bool LowSlice = Op.Opcode == NdOp::SUBBYTES && Op.NumInputs == 2 &&
                          Op.Inputs[1].isConst() && Op.Inputs[1].ConstVal == 0;
    if (!View && !LowSlice)
      break;
    V = Op.Inputs[0];
  }
  return std::pair{V.Id, V.SSAVer};
}

// The values a conditional branch decides on: the operands of the
// comparisons its condition combines.  A loop's counter is one; it is
// rarely the result when the function also computes a floating value.
static std::set<ValueKey>
branchTestedValues(const MedFunc &Func,
                   const std::map<ValueKey, const MedOp *> &Defs) {
  std::set<ValueKey> BranchTested;
  for (const auto &Blk : Func.Blocks)
    for (const auto &Op : Blk.Ops) {
      if (Op.Opcode != NdOp::COND_BR || Op.NumInputs < 2)
        continue;
      std::vector<MedVar> Pending{Op.Inputs[1]};
      for (int Steps = 0;
           !Pending.empty() &&
           Steps < ::neverd::limits::ir::kMedTypePassInferReturnTypeStepsLimit;
           ++Steps) {
        const MedVar V = Pending.back();
        Pending.pop_back();
        if (V.isConst())
          continue;
        const auto It = Defs.find({V.Id, V.SSAVer});
        if (It == Defs.end())
          continue;
        const MedOp &Def = *It->second;
        switch (Def.Opcode) {
        case NdOp::BOOL_NOT:
        case NdOp::BOOL_AND:
        case NdOp::BOOL_OR:
        case NdOp::BOOL_XOR:
        case NdOp::COPY:
        case NdOp::INT_ZEXT:
          for (uint8_t I = 0; I < Def.NumInputs; ++I)
            Pending.push_back(Def.Inputs[I]);
          break;
        case NdOp::INT_EQUAL:
        case NdOp::INT_NOTEQUAL:
        case NdOp::INT_LESS:
        case NdOp::INT_SLESS:
        case NdOp::INT_LESSEQUAL:
        case NdOp::INT_SLESSEQUAL:
        case NdOp::FLOAT_EQUAL:
        case NdOp::FLOAT_NOTEQUAL:
        case NdOp::FLOAT_LESS:
        case NdOp::FLOAT_LESSEQUAL:
          for (uint8_t I = 0; I < Def.NumInputs; ++I)
            if (!Def.Inputs[I].isConst())
              BranchTested.insert(viewRoot(Def.Inputs[I], Defs));
          break;
        default:
          break;
        }
      }
    }
  return BranchTested;
}

TypeRef forwardedAArch64WordResult(const MedFunc &Func) {
  if (Func.SourceTypeHint || !Func.MultiReturn.empty())
    return {};
  const auto X0 = getTargetRegInfo(Arch::AArch64).IntReturnReg;
  TypeRef Result;
  for (const auto &Block : Func.Blocks) {
    if (Block.Ops.empty() || Block.Ops.back().Opcode != NdOp::RETURN)
      continue;
    // The extension emitted by bindSourceCalls belongs to the call, not
    // to the wrapper. A later W0 rewrite is a different result, even if
    // its low bits happen to agree. Do not look through another call or
    // assume what reached the exit from another block.
    auto Ops = llvm::ArrayRef(Block.Ops).drop_back();
    while (!Ops.empty()) {
      const auto &Op = Ops.back();
      if (Op.Opcode == NdOp::CALL || Op.Opcode == NdOp::INDIR_CALL ||
          !Op.IntrinsicOutputs.empty())
        return {};
      if (Op.Output.Kind == MedVar::Reg && Op.Output.RegOff == X0)
        break;
      Ops = Ops.drop_back();
    }
    if (Ops.size() < 2)
      return {};
    const auto &Extend = Ops.back();
    const auto &Call = Ops[Ops.size() - 2];
    if (Extend.Opcode != NdOp::INT_ZEXT || Extend.Output.Size != 8 ||
        Extend.NumInputs != 1 || Extend.Inputs[0].Size != 4 ||
        Call.Opcode != NdOp::CALL || !Call.SourceCallHint ||
        Call.Addr != Extend.Addr || Call.Output.Kind != MedVar::Temp ||
        Call.Output.Size != 4 || Call.Output != Extend.Inputs[0])
      return {};
    const auto &Type = Call.SourceCallHint->Signature.ReturnType;
    if (!Type || Type->Kind != NdTypeKind::Int || Type->Size != 4 ||
        (Result && Result->IsSigned != Type->IsSigned))
      return {};
    Result = Type;
  }
  return Result;
}

static TypeRef
inferReturnType(const MedFunc &Func, const TargetRegInfo &TRI, Arch TheArch,
                bool &ReturnViaX87, uint16_t &DefinedReturnBytes,
                const std::map<va_t, uint16_t> *CalleeFloatReturns) {
  ReturnViaX87 = false;
  DefinedReturnBytes = 0;
  // An interrupt handler gives back nothing: what its return leaves in a
  // register is what it restored there for the code it interrupted.
  if (Func.PreservesAllRegisters)
    return NdType::makeVoid();
  // The declaration says which register holds the result, over anything the
  // body shows: a float kept in a saved register while a call returns an
  // integer looked like a function that returns the integer.
  if (Func.DeclaredFloatReturnBytes)
    return NdType::makeFloat(Func.DeclaredFloatReturnBytes);
  // Every explicit RETURN already carries the ECX value. Inferring a
  // width from the unmodified data in AX could replace that value with
  // the first parameter, even after constant propagation proved an error.
  if (Func.ExactRegisterParameters && isX86LinuxBoundUserStore(Func, TheArch))
    return NdType::makeInt(4, true);
  // An exact i386 entry can explicitly return the joined incoming
  // EDX:EAX (a null static-call trampoline). No instruction has to
  // write EAX. Inferring a word from that register alone truncates the
  // result when the caller and the trampoline are selected together.
  if (TheArch == Arch::X86 && Func.ExactRegisterParameters &&
      Func.Blocks.size() == 1 && !Func.SourceTypeHint) {
    const auto &Ops = Func.Blocks.front().Ops;
    if (Ops.size() >= 2) {
      const auto &Ret = Ops.back();
      const auto &Join = Ops[Ops.size() - 2];
      auto Word = [](const MedVar &V, uint64_t Reg) {
        return V.Kind == MedVar::Reg && V.RegOff == Reg && V.Size == 4 &&
               V.SSAVer == 0;
      };
      if (Ret.Opcode == NdOp::RETURN && Ret.NumInputs == 1 &&
          Ret.Addr == Func.Entry && Join.Opcode == NdOp::CONCAT &&
          Join.NumInputs == 2 && Ret.Inputs[0] == Join.Output &&
          Join.Output.Size == 8 && Word(Join.Inputs[0], TRI.IntReturnReg2) &&
          Word(Join.Inputs[1], TRI.IntReturnReg)) {
        DefinedReturnBytes = 8;
        return NdType::makeInt(8, false);
      }
    }
  }
  uint16_t DefaultSize = TRI.PointerSize > 0 ? TRI.PointerSize : 4;

  // The epilogue register-restore filter below applies to x86/x86-64: a `pop`
  // into the integer return register right before `ret` is a stack-cleanup /
  // PIC-base restore (i386 `pop eax` for the GOT base, x86-64 `pop rax` undoing
  // a `push rax` stack-alignment for a call), not a computed return value — it
  // must not mask a genuine floating-point result left in XMM0 (clang's
  // internal convention returns a double there).  The filter matches only a
  // LOAD directly from the stack pointer (a `pop`); a genuine frame-slot int
  // return
  // (`mov rax,[rsp+k]`, address `rsp+k`) is not matched.  AArch64 returns FP
  // bits through the integer return register via a genuine `[sp]` reload
  // (soft-float external returns), which must NOT be filtered, so it stays off
  // there.
  const bool FilterRestore = (TheArch == Arch::X86 || TheArch == Arch::X64);

  std::map<std::pair<int, int>, const MedOp *> Defs;
  bool HasStackStoreCandidate = false;
  for (const auto &Blk : Func.Blocks)
    for (const auto &Op : Blk.Ops) {
      if (!HasStackStoreCandidate &&
          (Op.Opcode == NdOp::STORE ||
           (hasValidMedIntrinsicId(Op) &&
            Op.Inputs[0].ConstVal == unsigned(Intrinsic::X86F16CStoreState))))
        HasStackStoreCandidate = true;
      if (Op.Output.Size > 0)
        Defs[{Op.Output.Id, Op.Output.SSAVer}] = &Op;
    }

  std::map<std::pair<int, int>, const PhiNode *> PhiDefs;
  for (const auto &Blk : Func.Blocks)
    for (const auto &Phi : Blk.Phis)
      if (Phi.Output.Size > 0)
        PhiDefs[{Phi.Output.Id, Phi.Output.SSAVer}] = &Phi;

  std::optional<DefinedLowBytes> Defined;
  const auto DefinedBytes = [&](const MedVar &V) {
    if (!Defined)
      Defined.emplace(Func, Defs, PhiDefs, TRI, CalleeFloatReturns);
    return (*Defined)(V);
  };

  std::optional<std::map<ValueKey, uint16_t>> ForwardedFloat;
  auto FloatWidth = [&](const MedVar &Value) {
    uint16_t Width = fpReturnElemSize(Defs, Value, 0);
    if (!Value.isConst()) {
      if (!ForwardedFloat)
        ForwardedFloat = forwardedFloatWidths(Func, TRI, CalleeFloatReturns);
      if (const auto Known = ForwardedFloat->find({Value.Id, Value.SSAVer});
          Known != ForwardedFloat->end() && Known->second <= Value.Size)
        Width = std::max(Width, Known->second);
    }
    return Width && DefinedBytes(Value) >= Width ? Width : uint16_t{0};
  };

  // CFG construction owns the logical x87 top at every return. Its carrier
  // remains eighty bits, but a declared float/double call result or an IEEE
  // value extended into it needs only that source precision. Every return
  // must agree; arithmetic, unknown values and unresolved PHIs retain fp80.
  if (Func.ExplicitX87ReturnValue) {
    ReturnViaX87 = true;
    DefinedReturnBytes = 10;
    uint16_t Bytes = 0;
    for (const auto &Block : Func.Blocks)
      for (const auto &Op : Block.Ops)
        if (Op.Opcode == NdOp::RETURN) {
          const uint16_t Width =
              Op.NumInputs == 1 ? exactX87SourceWidth(Defs, Op.Inputs[0], 0)
                                : 0;
          if (Width != 4 && Width != 8)
            return NdType::makeFloat(10);
          Bytes = std::max(Bytes, Width);
        }
    return NdType::makeFloat(Bytes ? Bytes : 10);
  }

  // Aggregate across *every* RETURN, not just the first: a function with an
  // early `return arg` (no return-register write — the FP argument is passed
  // straight through in XMM0/D0) and a separate computed `return expr` path
  // must be typed by the path that actually computes the result.  Any return
  // path that genuinely leaves a floating-point value in the FP return register
  // (fpReturnElemSize sees a real FLOAT producer, not a live-in self-copy)
  // wins.
  bool AnyVMXReturn = false;
  bool AllVMXReturns = isPowerPC(TheArch) && !Func.CallersReadIntegerResult;
  bool AnyFloat = false;
  uint16_t BestFloatElem = 0;
  const MedOp *BestInt = nullptr;
  uint16_t BestIntPhiWidth = 0;
  // The widest result some return path is seen to leave in the integer
  // return register.  It only widens the type chosen below: a 64-bit value
  // one path returns is not truncated by a sibling path's zero-extended
  // 32-bit write, whichever block comes first and wherever on its path the
  // value was written.
  uint16_t WidestReturnedBytes = 0;

  std::optional<std::set<ValueKey>> BranchTested;
  auto TestedByBranch = [&](const MedOp &Write) {
    if (!BranchTested)
      BranchTested = branchTestedValues(Func, Defs);
    return BranchTested->contains(viewRoot(Write.Output, Defs));
  };
  std::optional<ReturnStackWrites> ReturnWrites;
  const auto HasComputedStackWrite = [&](const MedOp &Load) {
    if (!HasStackStoreCandidate)
      return false;
    if (!ReturnWrites)
      ReturnWrites.emplace(Func, TRI, Defs);
    return ReturnWrites->computed(Load);
  };
  // How many operations other than a merge or a return read a value.  A
  // result the function computes is read by nothing else before it returns.
  std::optional<std::map<ValueKey, unsigned>> BodyReaders;
  auto ReadersInBody = [&](const MedVar &Value) -> unsigned {
    if (!BodyReaders) {
      BodyReaders.emplace();
      for (const auto &Blk : Func.Blocks)
        for (const auto &Op : Blk.Ops) {
          if (Op.Opcode == NdOp::RETURN)
            continue;
          std::set<ValueKey> Read;
          for (uint8_t I = 0; I < Op.NumInputs; ++I)
            if (!Op.Inputs[I].isConst())
              Read.insert({Op.Inputs[I].Id, Op.Inputs[I].SSAVer});
          for (const ValueKey &Key : Read)
            ++(*BodyReaders)[Key];
        }
    }
    const auto Found = BodyReaders->find({Value.Id, Value.SSAVer});
    return Found == BodyReaders->end() ? 0 : Found->second;
  };
  auto ReadInBody = [&](const MedVar &Value) {
    return ReadersInBody(Value) != 0;
  };
  // Whether the body reads the scalar that \p Write leaves in the low lane of
  // its register: from the register, or before the write joins it with the
  // other lanes, as `minss xmm0, [rsi]; movss [rsi], xmm0` stores it.
  auto ScalarReadInBody = [&](const MedOp &Write) {
    if (ReadInBody(Write.Output))
      return true;
    const MedOp *Op = &Write;
    for (int Depth = 0; Depth < limits::ir::kMedTypePassViewRootDLimit;
         ++Depth) {
      const bool Joins = Op->Opcode == NdOp::CONCAT && Op->NumInputs == 2;
      if (!Joins && (Op->Opcode != NdOp::COPY || Op->NumInputs != 1))
        break;
      const MedVar &Scalar = Op->Inputs[Joins ? 1 : 0];
      if (Scalar.isConst())
        break;
      // The operation followed here is one of the readers.
      if (ReadersInBody(Scalar) > 1)
        return true;
      const auto Def = Defs.find({Scalar.Id, Scalar.SSAVer});
      if (Def == Defs.end())
        break;
      Op = Def->second;
    }
    return false;
  };
  // Whether a merged epilogue's integer-return PHI takes, on every edge, the
  // predecessor's last integer-return write, made after the value the
  // floating-return PHI \p Float takes on that edge. find's
  // get_relative_timestamp leaves strtod's double or its square in XMM0, then
  // writes EAX's 1 or 0 on both paths to its shared `pop rbx; ret`.
  auto IntegerWrittenLast = [&](const MedBlock &Join, const PhiNode &Float) {
    const auto Writes = [](const MedOp &Op, uint64_t RegOff) {
      return Op.Output.Kind == MedVar::Reg && Op.Output.Size &&
             Op.Output.RegOff == RegOff && Op.Opcode != NdOp::SUBBYTES;
    };
    if (Float.ExceptionalEntry || Float.Args.empty())
      return false;
    // As for in-block writes, a value some branch decides on is a control
    // value (a loop counter beside a floating accumulator), and a result is
    // read by nothing but the return.
    for (const auto &Phi : Join.Phis) {
      if (Phi.Output.Kind != MedVar::Reg ||
          Phi.Output.RegOff != TRI.IntReturnReg || Phi.ExceptionalEntry ||
          Phi.Args.size() != Float.Args.size() || ReadInBody(Phi.Output))
        continue;
      bool Later = true;
      for (const auto &[Pred, Value] : Phi.Args) {
        const auto FloatArm =
            std::find_if(Float.Args.begin(), Float.Args.end(),
                         [&](const auto &Arm) { return Arm.first == Pred; });
        if (FloatArm == Float.Args.end() || Pred < 0 ||
            Pred >= static_cast<int>(Func.Blocks.size())) {
          Later = false;
          break;
        }
        const MedBlock &Source = Func.Blocks[Pred];
        std::optional<size_t> IntAt, FloatAt;
        for (size_t I = 0; I < Source.Ops.size(); ++I) {
          const MedOp &Op = Source.Ops[I];
          if (Writes(Op, TRI.IntReturnReg))
            IntAt = I;
          if (FloatArm->second.isConst() ? Writes(Op, TRI.FPReturnReg)
                                         : Op.Output == FloatArm->second)
            FloatAt = I;
        }
        if (!IntAt) {
          Later = false;
          break;
        }
        const MedOp &Last = Source.Ops[*IntAt];
        const bool Arrives = Value.isConst()
                                 ? Last.Opcode == NdOp::COPY &&
                                       Last.NumInputs == 1 &&
                                       Last.Inputs[0].isConst() &&
                                       Last.Inputs[0].ConstVal == Value.ConstVal
                                 : Last.Output == Value;
        if (!Arrives || TestedByBranch(Last) ||
            (FilterRestore && isReturnRegRestore(Defs, Source, Last, TRI,
                                                 HasComputedStackWrite)) ||
            (FloatAt && *FloatAt > *IntAt)) {
          Later = false;
          break;
        }
      }
      if (Later)
        return true;
    }
    return false;
  };
  // Whether \p Op of \p Block writes the integer result.  A SUBBYTES is
  // usually a narrower view of the register, which writes nothing.  One that
  // fills the whole register is a write: a division's quotient comes out of
  // its double-width result that way.
  // What a stack protector check leaves in the return register is no
  // result: GCC makes it there where the function returns none in it, as
  // in a function that returns a double.
  const MedStackGuard StackGuard(Func, TheArch);
  auto WritesIntegerResult = [&](const MedBlock &Block, const MedOp &Op) {
    return Op.Output.Kind == MedVar::Reg && Op.Output.Size != 0 &&
           Op.Output.RegOff == TRI.IntReturnReg &&
           !StackGuard.holds(Op.Output) &&
           (Op.Opcode != NdOp::SUBBYTES || Op.Output.Size == TRI.PointerSize) &&
           !(FilterRestore &&
             isReturnRegRestore(Defs, Block, Op, TRI, HasComputedStackWrite));
  };
  // What \p Op keeps of the register whose low bytes it writes, as an x86
  // sub-register write does: the bytes written and the value the rest is
  // kept from.  The new bytes are merged under a mask, or joined to the
  // register's upper bytes.
  auto KeptAbove =
      [&](const MedOp &Op) -> std::optional<std::pair<uint16_t, MedVar>> {
    if (const auto Merge = mergedLowWrite(Defs, Op, Op.Output.Size))
      return std::pair{Merge->Low, Merge->Old};
    if (Op.Opcode != NdOp::CONCAT || Op.NumInputs != 2 ||
        Op.Inputs[0].isConst())
      return std::nullopt;
    const auto High = Defs.find({Op.Inputs[0].Id, Op.Inputs[0].SSAVer});
    if (High == Defs.end() || High->second->Opcode != NdOp::SUBBYTES ||
        High->second->NumInputs != 2 || !High->second->Inputs[1].isConst() ||
        High->second->Inputs[1].ConstVal != Op.Inputs[1].Size ||
        High->second->Inputs[0].Size != Op.Output.Size)
      return std::nullopt;
    return std::pair{Op.Inputs[1].Size, High->second->Inputs[0]};
  };
  // The bytes of the result a write of the integer return register is seen
  // to leave.  A zero-extension leaves its source's, which is how a 64-bit
  // target writes any narrower result, and a constant those a zero-extended
  // 32-bit write could not have left; an address leaves a pointer's either
  // way.  A sub-register write leaves its own and what the register held; a
  // merge what its arms leave.  A value this function did not write shows
  // nothing.  Any other write leaves all it writes.
  std::set<std::pair<int, int>> MergesSeen;
  std::function<uint16_t(const MedVar &, int)> HeldBytes;
  // An address is all of a pointer, however few bytes hold it in this image:
  // the pointer's bytes where \p Value is one, as a constant or the copy of
  // one a 32-bit move makes.
  auto AddressBytes = [&](const MedVar &Value) -> uint16_t {
    const MedVar *Constant = &Value;
    if (!Value.isConst()) {
      const auto Def = Defs.find({Value.Id, Value.SSAVer});
      if (Def == Defs.end() || Def->second->Opcode != NdOp::COPY ||
          Def->second->NumInputs != 1)
        return 0;
      Constant = &Def->second->Inputs[0];
    }
    return Constant->isConst() && isAddressProvenance(Constant->Provenance)
               ? TRI.PointerSize
               : uint16_t{0};
  };
  auto WrittenBytes = [&](const MedOp &Write, int Depth = 0) -> uint16_t {
    uint16_t Bytes = 0;
    const MedOp *Op = &Write;
    for (;; ++Depth) {
      // The register takes a merged value through a temporary.
      if (Op->Opcode == NdOp::COPY && Op->NumInputs == 1 &&
          Op->Inputs[0].Kind == MedVar::Temp &&
          Op->Inputs[0].Size == Op->Output.Size)
        if (const auto Value =
                Defs.find({Op->Inputs[0].Id, Op->Inputs[0].SSAVer});
            Value != Defs.end())
          Op = Value->second;
      if (Op->Opcode == NdOp::INT_ZEXT && Op->NumInputs >= 1)
        return std::max(
            {Bytes, Op->Inputs[0].Size, AddressBytes(Op->Inputs[0])});
      if (Op->Opcode == NdOp::COPY && Op->NumInputs == 1 &&
          Op->Inputs[0].isConst())
        return std::max(Bytes, HeldBytes(Op->Inputs[0], Depth));
      const auto Kept = KeptAbove(*Op);
      if (!Kept)
        return std::max(Bytes, Op->Output.Size);
      Bytes = std::max(Bytes, Kept->first);
      // No further back: what was found stands.
      if (Depth >=
          ::neverd::limits::ir::kMedTypePassIntRetEffWidthRecDepthLimit)
        return Bytes;
      const auto Old = Kept->second.isConst()
                           ? Defs.end()
                           : Defs.find({Kept->second.Id, Kept->second.SSAVer});
      if (Old == Defs.end())
        return std::max(Bytes, HeldBytes(Kept->second, Depth + 1));
      Op = Old->second;
    }
  };
  HeldBytes = [&](const MedVar &Value, int Depth) -> uint16_t {
    constexpr uint16_t ZeroExtendedBytes = 4;
    if (Value.isConst())
      return std::max(AddressBytes(Value),
                      Value.Size > ZeroExtendedBytes &&
                              Value.ConstVal >> (ZeroExtendedBytes * 8) == 0
                          ? ZeroExtendedBytes
                          : Value.Size);
    if (const auto Def = Defs.find({Value.Id, Value.SSAVer}); Def != Defs.end())
      return WrittenBytes(*Def->second, Depth);
    const auto Merge = PhiDefs.find({Value.Id, Value.SSAVer});
    if (Merge == PhiDefs.end() ||
        !MergesSeen.insert({Value.Id, Value.SSAVer}).second)
      return 0;
    uint16_t Bytes = 0;
    for (const auto &Arm : Merge->second->Args)
      Bytes = std::max(Bytes, HeldBytes(Arm.second, Depth));
    return Bytes;
  };
  // The bytes \p Return hands back in the register its block writes in part:
  // where it reads all of it, the write is spliced into what the rest of the
  // register keeps. A caller may read those bytes too.
  const auto SplicedBytes = [&](const MedOp &Return) -> uint16_t {
    if (!TRI.ReturnOperandIsValue || Return.NumInputs != 1)
      return 0;
    const auto Def = Defs.find({Return.Inputs[0].Id, Return.Inputs[0].SSAVer});
    if (Def == Defs.end())
      return 0;
    const MedOp &Op = *Def->second;
    const bool JoinsUpperBytes = Op.Opcode == NdOp::CONCAT &&
                                 Op.NumInputs == 2 && !Op.Inputs[0].isConst();
    return JoinsUpperBytes || KeptAbove(Op) ? WrittenBytes(Op) : uint16_t{0};
  };
  // The widest of the writes that reach the end of \p Return from the blocks
  // before it, each path followed back to its last write or merge of the
  // register.  A path with neither proves nothing of the result.
  auto ReachingWrittenBytes = [&](const MedBlock &Return) {
    uint16_t Bytes = 0;
    std::set<const MedBlock *> Seen{&Return};
    std::vector<const MedBlock *> Pending;
    auto Enter = [&](const MedBlock &Block) {
      for (int Pred : Block.Preds)
        if (Pred >= 0 && Pred < static_cast<int>(Func.Blocks.size()) &&
            Seen.insert(&Func.Blocks[Pred]).second)
          Pending.push_back(&Func.Blocks[Pred]);
    };
    Enter(Return);
    for (int Searched = 0;
         !Pending.empty() &&
         Searched < ::neverd::limits::ir::kMaxReturnRegisterWriteSearchBlocks;
         ++Searched) {
      const MedBlock &Block = *Pending.back();
      Pending.pop_back();
      const auto Write = std::find_if(
          Block.Ops.rbegin(), Block.Ops.rend(),
          [&](const MedOp &Op) { return WritesIntegerResult(Block, Op); });
      if (Write != Block.Ops.rend()) {
        Bytes = std::max(Bytes, WrittenBytes(*Write));
        continue;
      }
      bool Merged = false;
      for (const auto &Phi : Block.Phis)
        if (Phi.Output.Kind == MedVar::Reg &&
            Phi.Output.RegOff == TRI.IntReturnReg) {
          Merged = true;
          Bytes = std::max(Bytes, HeldBytes(Phi.Output, 0));
        }
      // What an unwinder leaves in the register is no result of this
      // function's.
      if (!Merged && Block.ExceptionalPreds.empty())
        Enter(Block);
    }
    return Bytes;
  };
  // A bound i386 entry can explicitly return AL on every exit. A copy
  // transporting the predicate in EAX is not a four-byte result. Look
  // at the RETURN operands, never just the last partial register write.
  bool AllByteResults = TheArch == Arch::X86 && Func.ExactRegisterParameters &&
                        !Func.SourceTypeHint;
  bool SawReturn = false;
  for (const auto &Blk : Func.Blocks) {
    for (auto Rit = Blk.Ops.rbegin(); Rit != Blk.Ops.rend(); ++Rit) {
      if (Rit->Opcode != NdOp::RETURN)
        continue;
      SawReturn = true;
      AllByteResults =
          AllByteResults && Rit->NumInputs == 1 && Rit->Inputs[0].Size == 1;

      // Pick the *widest* non-SUBBYTES write to the integer return register,
      // not the first one in reverse order.  A trailing narrow sub-register
      // COPY (e.g. `COPY W0` emitted right after `COPY X0` for `mov x0,x8`)
      // must not shrink the inferred return type (bugs #156/#157d).  The
      // int-vs-float category is still decided by whichever return register
      // was written closest to the RETURN.
      const MedOp *WidestInt = nullptr;
      int IntDist = -1;
      const MedOp *FirstFloat = nullptr;
      uint16_t FloatElem = 0;
      int FloatDist = -1;
      bool FirstFloatViaX87 = false;
      bool FloatViaPhi = false;
      const MedOp *FPRegWriteOp =
          nullptr; // closest FP-return-reg write (any op)
      const MedOp *VMXWrite = nullptr;
      // An integer write before the RETURN's own block decides between an
      // integer and a floating result, but not the integer's width: a loop
      // that computes a `long` in a zero-extending 32-bit write returns all
      // of the register.
      const MedOp *EarlierInt = nullptr;

      int Dist = 0;
      // A RETURN alone in its block reads the values written before it: a
      // loop's exit block holds only `ret`.  Follow single predecessors.
      const MedBlock *ScanBlk = &Blk;
      auto ScanFrom = Rit + 1;
      for (int Hops = 0;; ++Hops) {
        if (ScanFrom == ScanBlk->Ops.rend()) {
          const bool Found =
              IntDist >= 0 || FPRegWriteOp || VMXWrite || FirstFloat;
          if (Found ||
              Hops >= ::neverd::limits::ir::kMaxTypeInferencePredecessorHops ||
              !ScanBlk->Phis.empty() || ScanBlk->Preds.size() != 1 ||
              !ScanBlk->ExceptionalPreds.empty())
            break;
          const int Pred = ScanBlk->Preds.front();
          if (Pred < 0 || Pred >= static_cast<int>(Func.Blocks.size()) ||
              &Func.Blocks[Pred] == &Blk)
            break;
          ScanBlk = &Func.Blocks[Pred];
          ScanFrom = ScanBlk->Ops.rbegin();
          continue;
        }
        const auto Rit2 = ScanFrom++;
        const int OpDist = Dist++;
        // A call clobbers v2. An earlier VMX write cannot reach this return.
        if (AllVMXReturns && !VMXWrite &&
            (Rit2->Opcode == NdOp::CALL || Rit2->Opcode == NdOp::INDIR_CALL))
          AllVMXReturns = false;
        if (Rit2->Output.Kind != MedVar::Reg || Rit2->Output.Size == 0)
          continue;
        if (AllVMXReturns && !VMXWrite &&
            Rit2->Output.RegOff == TRI.fpReturnModelReg(true))
          VMXWrite = &*Rit2;

        if (WritesIntegerResult(*ScanBlk, *Rit2)) {
          if (IntDist < 0)
            IntDist = OpDist;
          if (ScanBlk != &Blk) {
            if (!EarlierInt)
              EarlierInt = &*Rit2;
          } else if (!WidestInt || Rit2->Output.Size > WidestInt->Output.Size) {
            WidestInt = &*Rit2;
          }
        }

        // The x87 stack may be popped between an earlier block's write and
        // the RETURN (an integer function's cleanup `fstp`), so only the
        // RETURN's own block shows which x87 slot holds a result.
        if (ScanBlk != &Blk && TRI.isX87ReturnReg(Rit2->Output.RegOff))
          continue;
        const bool IsFPRegReturn =
            TRI.hasFPReturnReg() && Rit2->Output.RegOff == TRI.FPReturnReg;
        // The x87 TOP rotates, so the physical slot carrying the logical ST0
        // return may be any ST0..ST7 register after stack fixup.
        const bool IsX87Return = !Func.ConsumesX87Argument &&
                                 !Func.ReturnsNoX87Value &&
                                 TRI.isX87ReturnReg(Rit2->Output.RegOff) &&
                                 !isX87StackSelfCopy(*Rit2, TRI);
        if (IsFPRegReturn || IsX87Return) {
          if (IsFPRegReturn && !FPRegWriteOp)
            FPRegWriteOp =
                &*Rit2; // closest write, used by the constant fallback
          if (!FirstFloat) {
            uint16_t E = IsX87Return ? x87ReturnElemSize(Defs, Rit2->Output, 0)
                                     : FloatWidth(Rit2->Output);
            if (!E && IsFPRegReturn)
              E = scalarFPLoadElemSize(Defs, Rit2->Output, 0);
            if (!E && IsFPRegReturn)
              E = declaredFloatCallBytes(*Rit2, TRI, CalleeFloatReturns);
            if (E) {
              FirstFloat = &*Rit2;
              FloatElem = E;
              FloatDist = OpDist;
              FirstFloatViaX87 = IsX87Return;
            }
          }
        }
      }

      // The PPC vector bank is separate from the scalar FPRs. A whole VMX
      // producer reaching v2 at every exit proves a vector result.
      if (AllVMXReturns) {
        AllVMXReturns =
            IntDist < 0 && VMXWrite &&
            (!FirstFloat || VMXWrite == FirstFloat) &&
            hasValidMedIntrinsicId(*VMXWrite) &&
            VMXWrite->Inputs[0].ConstVal < unsigned(Intrinsic::_Count) &&
            ppc::vmxBinaryForm(
                static_cast<Intrinsic>(VMXWrite->Inputs[0].ConstVal));
        AnyVMXReturn |= AllVMXReturns;
      }

      // A shared epilogue can merge every return path before a single `ret`,
      // leaving the RETURN's own block with no return-register *write* — the FP
      // result is carried across the merge by an FP-return-register PHI (an
      // i386/ARM FP-returning recursive callee: `n<=0` passes the FP argument
      // through, the recursive arm computes it, and both join at the common
      // `add sp / pop / ret`).  Treat such a PHI as a floating-point return
      // when its arms trace to genuine FP producers AND the block does not
      // convert the FP value to an integer for the result (an `(int)acc`
      // reduction returns the converted integer, signalled by a float-to-int op
      // here). Gated on no in-block integer-return write: a genuine integer
      // return materializes the result in the int return register here (an FP
      // value reinterpreted to int via `vmov r0,s0` / store-load `memcpy`, then
      // returned), which must win over a merge-point FP PHI that is only an
      // intermediate.  The recursive FP callee has no such write — its FP PHI
      // is the live result returned in V0/D0.
      if (!FirstFloat && !WidestInt && TRI.hasFPReturnReg()) {
        bool ConvertsToInt = false;
        for (const auto &Op2 : Blk.Ops)
          if (Op2.Opcode == NdOp::FLOAT_FLOAT2INT) {
            ConvertsToInt = true;
            break;
          }
        if (!ConvertsToInt)
          for (const auto &Phi : Blk.Phis) {
            if (Phi.Output.Kind != MedVar::Reg ||
                Phi.Output.RegOff != TRI.FPReturnReg)
              continue;
            uint16_t CandidateWidth = 0;
            for (const auto &A : Phi.Args) {
              uint16_t E = FloatWidth(A.second);
              if (!E)
                E = scalarFPLoadElemSize(Defs, A.second, 0);
              CandidateWidth = std::max(CandidateWidth, E);
            }
            // Do not choose a narrow arm merely because it appears first:
            // a wider scalar candidate needs those bytes on every path.
            // Where every path writes the integer return register after the
            // value this PHI takes, the integer is the result, as for writes
            // in the RETURN's own block.
            if (CandidateWidth && DefinedBytes(Phi.Output) >= CandidateWidth &&
                !IntegerWrittenLast(Blk, Phi)) {
              FloatElem = CandidateWidth;
              FloatDist = 0;
              FloatViaPhi = true;
            }
            if (FloatViaPhi)
              break;
          }
      }

      // Constant FP return fallback: the FP return register is written near the
      // RETURN with no FP-producer / FP-load provenance (a floating constant
      // moved in via `fmov d0,xN`) AND no integer return register is written,
      // so the result is left solely in the FP register -> scalar FP return.
      // Without this a leaf `return 3.5;` at -O2 is mistyped as an integer
      // return that reads the never-written int return register (returning 0).
      uint16_t FloatFallbackElem = 0;
      if (!FirstFloat && !FloatViaPhi && IntDist < 0 && FPRegWriteOp)
        FloatFallbackElem = fpReturnFallbackElem(*FPRegWriteOp);

      bool UseFloat = (FirstFloat || FloatViaPhi || FloatFallbackElem) &&
                      (IntDist < 0 || FloatDist <= IntDist);
      // When both registers hold a value, the one a branch decides on is
      // the loop's control value, and the other the result: computed, and
      // read by nothing but the loop's merge.
      const MedOp *IntWrite = WidestInt ? WidestInt : EarlierInt;
      if (FirstFloat && IntWrite) {
        const bool IntTested = TestedByBranch(*IntWrite);
        const bool FloatTested = TestedByBranch(*FirstFloat);
        if (IntTested && !FloatTested && !ScalarReadInBody(*FirstFloat))
          UseFloat = true;
        else if (FloatTested && !IntTested && !ReadInBody(IntWrite->Output))
          UseFloat = false;
      }
      // What the callers read settles it over anything the body shows, and
      // so does a return that holds no float at all.
      if (Func.CallersReadIntegerResult || Func.ReturnHoldsNoFloat)
        UseFloat = false;
      if (UseFloat) {
        AnyFloat = true;
        ReturnViaX87 |= FirstFloatViaX87;
        uint16_t E = FloatElem ? FloatElem : FloatFallbackElem;
        if (E > BestFloatElem)
          BestFloatElem = E;
      } else if (WidestInt &&
                 (!BestInt || WidestInt->Output.Size > BestInt->Output.Size)) {
        BestInt = WidestInt;
      }
      // What this path leaves, in its own block or one before it.
      if (!UseFloat)
        if (const MedOp *Write = WidestInt ? WidestInt : EarlierInt)
          WidestReturnedBytes = std::max(
              {WidestReturnedBytes, WrittenBytes(*Write), SplicedBytes(*Rit)});

      // No in-block integer-return write: the result may arrive through a
      // return-register PHI at a merged epilogue.  Type it by the widest
      // effective width of the PHI arguments so an i64 result returned via the
      // merge is not truncated by a sibling narrow `return 0` path.
      if (!UseFloat && IntDist < 0) {
        bool Merged = false;
        for (const auto &Phi : Blk.Phis)
          if (Phi.Output.Kind == MedVar::Reg &&
              Phi.Output.RegOff == TRI.IntReturnReg) {
            Merged = true;
            for (const auto &A : Phi.Args) {
              uint16_t W = intRetEffWidth(Defs, PhiDefs, A.second, 0);
              if (W > BestIntPhiWidth)
                BestIntPhiWidth = W;
            }
          }
        // Neither: the register is as the blocks before this one left it.
        if (!Merged)
          WidestReturnedBytes =
              std::max(WidestReturnedBytes, ReachingWrittenBytes(Blk));
      }
    }
  }

  if (AllByteResults && SawReturn) {
    DefinedReturnBytes = 1;
    return NdType::makeInt(1, false);
  }
  if (AllVMXReturns && AnyVMXReturn && !BestIntPhiWidth &&
      !WidestReturnedBytes) {
    DefinedReturnBytes = ppc::VectorBytes;
    return ppc::byteVectorType();
  }
  if (AnyFloat)
    return NdType::makeFloat(BestFloatElem ? BestFloatElem : 8);
  // Callers read what a call to this function leaves in the vector return
  // register, and none the integer result (settleFloatReturnsByCallers).
  // A scalar the body leaves there at every return is then the result,
  // though no floating operation computes it: jq's jv_number_value moves a
  // jv's number bits there (`movq %rsi, %xmm0`), and lua_tonumberx loads
  // its double on two paths that join before the stack check and the
  // return.  A return that holds what the function was entered with, or
  // what a callee left, shows none.
  if (Func.CallersReadFloatResult && !Func.ReturnHoldsNoFloat &&
      TRI.hasFPReturnReg())
    if (const uint16_t Bytes = scalarLeftAtEveryReturn(
            Func, TRI, TheArch, Defs, PhiDefs, CalleeFloatReturns,
            [&](const MedVar &Value) { return FloatWidth(Value); },
            DefinedBytes))
      return NdType::makeFloat(Bytes);
  uint16_t IntSize = 0;
  // A byte or halfword zero-extended into the register is unsigned: a signed
  // return type would sign-extend it.  A 32-bit value zero-extended into a
  // 64-bit register is how those targets write any 32-bit result.
  uint16_t ZeroExtendedSize = 0;
  if (BestInt) {
    const bool ZeroExtended =
        BestInt->Opcode == NdOp::INT_ZEXT && BestInt->NumInputs >= 1;
    IntSize = ZeroExtended ? BestInt->Inputs[0].Size : BestInt->Output.Size;
    if (ZeroExtended && IntSize < 4)
      ZeroExtendedSize = IntSize;
  }
  if (BestIntPhiWidth > IntSize)
    IntSize = BestIntPhiWidth;
  // Only a result some write already types is widened: where no return shows
  // a write, all of the register is the result below.
  if (IntSize && WidestReturnedBytes > IntSize)
    IntSize = WidestReturnedBytes;
  // A path that defines only the low bytes of the result over an undefined
  // entry value (`mov al, 1; ret`) bounds it: the declared type is no wider
  // than what every path defines, as a compiler returning `bool` guarantees.
  // What a return gives as the integer result: its operand, or where that
  // is the address it returns to (an AArch64 `ret`, !ReturnOperandIsValue),
  // the result register's last whole write or its PHI, in the return's block
  // or the chain of single predecessors before it.
  std::map<int, const MedBlock *> BlockOfId;
  for (const auto &Blk : Func.Blocks)
    BlockOfId.emplace(Blk.Id, &Blk);
  const auto ReturnedInteger = [&](const MedBlock &Blk,
                                   size_t Index) -> std::optional<MedVar> {
    const MedOp &Return = Blk.Ops[Index];
    if (TRI.ReturnOperandIsValue)
      return Return.NumInputs ? std::optional<MedVar>(Return.Inputs[0])
                              : std::nullopt;
    std::set<int> Seen;
    for (const MedBlock *Current = &Blk;
         Current && Seen.insert(Current->Id).second;) {
      for (size_t I = Current == &Blk ? Index : Current->Ops.size(); I-- > 0;) {
        const MedVar &Out = Current->Ops[I].Output;
        if (Out.Kind == MedVar::Reg && Out.RegOff == TRI.IntReturnReg &&
            Out.Size >= TRI.PointerSize)
          return Out;
      }
      for (const PhiNode &Phi : Current->Phis)
        if (Phi.Output.Kind == MedVar::Reg &&
            Phi.Output.RegOff == TRI.IntReturnReg &&
            Phi.Output.Size >= TRI.PointerSize)
          return Phi.Output;
      if (Current->Preds.size() != 1 || !Current->ExceptionalPreds.empty())
        return std::nullopt;
      const auto Pred = BlockOfId.find(Current->Preds.front());
      Current = Pred == BlockOfId.end() ? nullptr : Pred->second;
    }
    return std::nullopt;
  };
  uint16_t DefinedCap = 0;
  for (const auto &Blk : Func.Blocks)
    for (size_t I = 0; I < Blk.Ops.size(); ++I) {
      if (Blk.Ops[I].Opcode != NdOp::RETURN)
        continue;
      const std::optional<MedVar> Value = ReturnedInteger(Blk, I);
      if (!Value || Value->isConst() || Value->Size == 0)
        continue;
      const uint16_t Defined = DefinedBytes(*Value);
      if (Defined != 0 && Defined < Value->Size)
        DefinedCap = DefinedCap ? std::min(DefinedCap, Defined) : Defined;
    }
  if (DefinedCap) {
    const uint16_t Cap = DefinedCap >= 4 ? 4 : DefinedCap >= 2 ? 2 : 1;
    if (!IntSize || Cap <= IntSize) {
      IntSize = Cap;
      DefinedReturnBytes = Cap;
    }
  }
  if (TheArch == Arch::AArch64 && IntSize == 4)
    if (auto Forwarded = forwardedAArch64WordResult(Func))
      return Forwarded;
  if (IntSize)
    return NdType::makeInt(IntSize, /*S=*/IntSize != ZeroExtendedSize);
  return NdType::makeInt(DefaultSize);
}

//===----------------------------------------------------------------------===//
// Parameter type inference
//===----------------------------------------------------------------------===//

bool visitOriginalMemoryPointerInputs(
    const MedOp &Op, const std::map<std::pair<int, int>, const MedOp *> &Defs,
    llvm::function_ref<void(const MedVar &)> Record) {
  if (!hasValidMedIntrinsicId(Op))
    return false;
  // The original and replacement loads use the same address. The width,
  // capability and ordering selector do not represent pointer operands.
  constexpr auto Load = Intrinsic::A64_LinuxAlternativeLoad;
  if (Op.Inputs[0].ConstVal == static_cast<uint64_t>(Load)) {
    constexpr auto Roles = *intrinsicMemoryAccessRoles(Load);
    if (Op.DoesNotReturn || !Op.IntrinsicOutputs.empty() ||
        Op.MemoryAddressSpace != NdMemoryAddressSpace::Default ||
        !aarch64MemoryMedShapeIsValid(Op, Load, Roles))
      return true;
    const auto &Address = Op.Inputs[Roles.Address];
    Record(Address);
    // AArch64 ADD can define the address in a physical register. Follow
    // that exact full-width definition through one immediate displacement.
    // A register offset, a W write or a later definition is insufficient.
    // A register with no live-in may have version zero on its first
    // definition. The definition, not the version alone, proves the add.
    if (Address.Kind != MedVar::Reg || Address.Id < 0 || Address.SSAVer < 0)
      return true;
    const auto It = Defs.find({Address.Id, Address.SSAVer});
    if (It == Defs.end())
      return true;
    const MedOp &Add = *It->second;
    if (Add.Opcode == NdOp::INT_ADD && Add.NumInputs == 2 &&
        Add.Output.Kind == Address.Kind && Add.Output == Address &&
        Add.Output.RegOff == Address.RegOff && Add.Inputs[0].Id >= 0 &&
        !(Add.Inputs[0] == Address) && Add.Output.Size == Address.Size &&
        Add.Inputs[0].Size == Address.Size &&
        (Add.Inputs[0].Kind == MedVar::Reg ||
         Add.Inputs[0].Kind == MedVar::Param) &&
        Add.Inputs[0].SSAVer == 0 && Add.Inputs[1].isConst() &&
        (Add.Inputs[1].Size == 4 || Add.Inputs[1].Size == 8) &&
        llvm::isUInt<12>(Add.Inputs[1].ConstVal) &&
        !isAddressProvenance(Add.Inputs[1].Provenance))
      Record(Add.Inputs[0]);
    return true;
  }
  if (!isAArch64AddressMemoryIntrinsic(
          static_cast<Intrinsic>(Op.Inputs[0].ConstVal)))
    return false;
  if (aarch64AddressMemoryMedShapeIsValid(Op)) {
    const auto Instruction = *aarch64AddressMemoryInstruction(
        Op.Inputs[kAddressMemoryWordOperand + 1].ConstVal);
    if (!Instruction.stackBase())
      Record(Op.Inputs[kAddressMemoryBaseOperand + 1]);
    // As with an ordinary additive address, either full-width word may carry
    // the incoming pointer. This is source type inference only: the original
    // instruction still owns address evaluation. A narrowed or scaled index
    // is an offset and does not establish a pointer parameter.
    if (Instruction.usesFullWidthIndex() && !Instruction.indexShift())
      Record(Op.Inputs[kAddressMemoryIndexOperand + 1]);
  }
  return true;
}

namespace {
// A zero SSA version is not by itself a live-in: a call, local definition or
// PHI can own that version. Reuse this identity index for local address uses
// and interprocedural forwarding, without rebuilding it for each call edge.
class EntryParameterValues {
  using Key = std::tuple<MedVar::VarKind, int, int>;
  const MedFunc &Function;
  unsigned PointerBytes;
  std::set<Key> Defined;
  std::map<Key, size_t> Reloads;

  static Key key(const MedVar &Value) {
    return {Value.Kind, Value.Id, Value.SSAVer};
  }

  using Homes = std::map<int64_t, size_t>;

  // At low optimization levels an argument often goes straight to a
  // frame slot. Follow only a whole-word reload of that same entry value,
  // not every use of the slot or of the destination register.
  void indexEntrySpills(const TargetRegInfo &TRI,
                        const std::set<va_t> &FrameLocalLeaves) {
    if (Function.SkippedSSA || Function.Params.empty() ||
        Function.Blocks.empty())
      return;
    const auto &Entry = Function.Blocks.front();
    if (!Entry.Preds.empty() || Entry.isRuntimeEntry())
      return;
    EntryStackOffsetProof Stack(Function, TRI.TheArch, BinaryFormat::Unknown,
                                Function.EntryKind);
    Homes Initial;
    scanSpillBlock(Entry, Initial, Stack, TRI, FrameLocalLeaves);
    // One ordinary split, not a join. Copy the small set of live
    // parameter homes independently for the two arms of the test.
    if (Initial.empty() || Entry.Succs.empty() || Entry.Succs.size() > 2)
      return;
    for (const auto &B : Function.Blocks) {
      if (B.Preds.size() != 1 || B.Preds.front() != Entry.Id ||
          B.isRuntimeEntry() || !llvm::is_contained(Entry.Succs, B.Id))
        continue;
      Homes Arm = Initial;
      scanSpillBlock(B, Arm, Stack, TRI, FrameLocalLeaves);
    }
  }

  void scanSpillBlock(const MedBlock &B, Homes &Slots,
                      EntryStackOffsetProof &Stack, const TargetRegInfo &TRI,
                      const std::set<va_t> &FrameLocalLeaves) {
    const int64_t Word = PointerBytes;
    const MedVar *CurrentSP = nullptr;
    for (const auto &Op : B.Ops) {
      if (Op.Output.Kind == MedVar::Reg &&
          Op.Output.RegOff == TRI.StackPointer) {
        Slots.clear();
        CurrentSP = Op.Output.Size == PointerBytes ? &Op.Output : nullptr;
        continue;
      }
      if (Op.Opcode == NdOp::CALL && TRI.TheArch == Arch::X64 && CurrentSP &&
          !Slots.empty() && Op.NumInputs && Op.Inputs[0].isConst() &&
          FrameLocalLeaves.count(Op.Inputs[0].ConstVal)) {
        // The pushed return address and the leaf's writes are all below
        // the pre-call SP. A spill in the red zone cannot survive on this
        // proof. Use a fresh SP definition for a subsequent call.
        if (const auto Bottom = Stack.offset(*CurrentSP)) {
          Slots.erase(Slots.begin(), Slots.lower_bound(*Bottom));
          CurrentSP = nullptr;
          continue;
        }
      }
      // The protector can read the ABI thread word between a parameter
      // spill and its first use. This plain read cannot replace a frame
      // value. Its following save still needs the usual overlap check.
      if (Op.Opcode == NdOp::LOAD &&
          Op.MemoryAddressSpace != NdMemoryAddressSpace::Default &&
          Op.MemoryOrdering == NdMemoryOrdering::None && Op.NumInputs == 1 &&
          Op.Inputs[0].isConst() &&
          isThreadStackGuardWord(TRI.TheArch, Op.MemoryAddressSpace,
                                 Op.Inputs[0].ConstVal, Op.Output.Size))
        continue;
      if (Op.Opcode == NdOp::CALL || Op.Opcode == NdOp::INDIR_CALL ||
          Op.Opcode == NdOp::INTRINSIC ||
          safety::detail::isAtomicMemoryAccess(Op.Opcode) ||
          Op.MemoryOrdering != NdMemoryOrdering::None ||
          Op.MemoryAddressSpace != NdMemoryAddressSpace::Default) {
        Slots.clear();
        CurrentSP = nullptr;
        continue;
      }
      if (Op.Opcode == NdOp::STORE) {
        const auto *Stored = safety::detail::storedValue(Op);
        if (!Stored || !Stored->Size || Op.NumInputs != 2) {
          Slots.clear();
          continue;
        }
        const auto Index = incomingIndex(*Stored);
        if (!Index && Slots.empty())
          continue;
        const auto Offset = Stack.offset(Op.Inputs[0]);
        if (!Offset) {
          Slots.clear();
          continue;
        }
        // A nearby smaller scalar need not replace a pointer. Drop all
        // touched homes, including one straddling the first byte written.
        auto Touched = [&](const auto &Home) {
          return safety::detail::stackRangesOverlap(Home.first, PointerBytes,
                                                    *Offset, Stored->Size);
        };
        auto First = Slots.lower_bound(*Offset);
        if (First != Slots.begin() && Touched(*std::prev(First)))
          --First;
        while (First != Slots.end() && Touched(*First))
          First = Slots.erase(First);
        if (Index && *Offset <= -Word && *Offset % Word == 0 && !Op.Dead)
          Slots[*Offset] = *Index;
      } else if (!Slots.empty() && Op.Opcode == NdOp::LOAD &&
                 Op.NumInputs == 1 && Op.Output.Kind == MedVar::Temp &&
                 Op.Output.Id >= 0 && Op.Output.Size == PointerBytes &&
                 !Op.Dead) {
        if (const auto Offset = Stack.offset(Op.Inputs[0])) {
          const auto It = Slots.find(*Offset);
          if (It != Slots.end())
            Reloads.emplace(key(Op.Output), It->second);
        }
      }
    }
  }

public:
  EntryParameterValues(const MedFunc &Function, const TargetRegInfo &TRI,
                       const std::set<va_t> &FrameLocalLeaves = {})
      : Function(Function), PointerBytes(TRI.PointerSize) {
    auto Define = [&](const MedVar &Value) {
      if ((Value.Kind == MedVar::Reg || Value.Kind == MedVar::Param) &&
          Value.SSAVer == 0 && Value.Size >= PointerBytes)
        Defined.insert(key(Value));
    };
    for (const auto &Clobber : Function.CallClobbers)
      Define(Clobber.Value);
    for (const auto &Block : Function.Blocks) {
      for (const auto &Phi : Block.Phis)
        Define(Phi.Output);
      for (const auto &Op : Block.Ops) {
        // The converter's entry self-copy declares a live-in; it does not
        // replace its bits. Independently defined narrow views also do not
        // redefine the complete pointer carrier.
        if (Op.Opcode == NdOp::COPY && Op.NumInputs == 1 &&
            Op.Output == Op.Inputs[0] && Op.Output.Size == Op.Inputs[0].Size)
          continue;
        Define(Op.Output);
      }
    }
    indexEntrySpills(TRI, FrameLocalLeaves);
  }

  std::optional<size_t> parameterIndex(const MedVar &Value) const {
    if (Value.Kind != MedVar::Temp)
      return incomingIndex(Value);
    if (Value.Size == PointerBytes) {
      const auto It = Reloads.find(key(Value));
      if (It != Reloads.end())
        return It->second;
    }
    return std::nullopt;
  }

private:
  std::optional<size_t> incomingIndex(const MedVar &Value) const {
    if ((Value.Kind != MedVar::Reg && Value.Kind != MedVar::Param) ||
        (Value.Kind == MedVar::Reg && Value.Id < 0) || Value.SSAVer != 0 ||
        Value.Size != PointerBytes || Defined.count(key(Value)))
      return std::nullopt;
    std::optional<size_t> Index;
    for (size_t I = 0; I < Function.Params.size(); ++I) {
      const auto &Parameter = Function.Params[I];
      if (Parameter.Size != PointerBytes || Parameter.RegOff != Value.RegOff ||
          (Value.Kind == MedVar::Param &&
           (Parameter.Kind != MedVar::Param || Parameter.Id != Value.Id ||
            Parameter.SSAVer != Value.SSAVer)) ||
          (Value.Kind == MedVar::Reg && Parameter.RegOff == kNoParamReg))
        continue;
      if (Index)
        return std::nullopt;
      Index = I;
    }
    return Index;
  }
};

// The address of a narrow target may be carried by a wider memory op.
// Strip that extension only from an entire pointer-width address.
struct ParameterMemory {
  unsigned Word;
  const std::map<ValueKey, const MedOp *> &Defs;

  const MedOp *definition(const MedVar &V) const {
    if (V.Kind != MedVar::Reg && V.Kind != MedVar::Temp)
      return nullptr;
    auto It = Defs.find({V.Id, V.SSAVer});
    return It != Defs.end() && It->second->Output == V &&
                   It->second->Output.Size == V.Size
               ? It->second
               : nullptr;
  }
  const MedVar &address(const MedVar &V) const {
    if (V.Size > Word)
      if (auto *D = definition(V);
          D && D->Opcode == NdOp::INT_ZEXT && D->Inputs[0].Size == Word)
        return D->Inputs[0];
    return V;
  }
  const MedVar &stored(const MedVar &V) const {
    auto *D = definition(V);
    if (!D)
      return V;
    const auto &Input = D->Inputs[0];
    if (D->Opcode == NdOp::COPY && Input.Size == V.Size)
      return Input;
    // A low word taken from the zero extension of that same word.
    if (D->Opcode == NdOp::SUBBYTES && V.Size == Word &&
        D->Inputs[1].isConst() && !D->Inputs[1].ConstVal && Input.Size > Word &&
        address(Input).Size == Word)
      return address(Input);
    return V;
  }
};

static bool plainAccess(const MedOp &Op) {
  return !Op.Dead && !Op.SourceObserved &&
         (Op.Opcode != NdOp::STORE || Op.NumInputs == 2) &&
         Op.MemoryOrdering == NdMemoryOrdering::None &&
         Op.MemoryAddressSpace == NdMemoryAddressSpace::Default &&
         !x86NativeMemoryHasSegmentOffset(Op);
}

// A mutable incoming slot is not an immutable spill. What identifies its
// entry type is a whole-word reload used as a byte address and advanced in
// place. Never replace the memory reads with the incoming value.
static void findHomeCursors(const MedFunc &F, Arch A, ParameterMemory Memory,
                            const EntryParameterValues &Entry,
                            std::set<size_t> &Bytes) {
  if (F.MutableStackParamHomes.empty() || F.SkippedSSA || F.SourceTypeHint ||
      F.SourceParametersBound ||
      (F.ExceptionMetadata && F.ExceptionMetadata->hasLanguageTable()))
    return;
  struct Home {
    size_t Index;
    const MedOp *Read = nullptr;
    bool Rejected = false;
  };
  std::map<int64_t, Home> Homes;
  const auto Word = Memory.Word;
  for (const auto &[Index, At] : F.MutableStackParamHomes) {
    if (size_t(Index) >= F.Params.size() || F.Params[Index].Size != Word ||
        F.Params[Index].RegOff != kNoParamReg)
      continue;
    if (!Homes.emplace(At, Home{size_t(Index)}).second)
      return;
  }
  if (Homes.empty())
    return;
  EntryStackOffsetProof Stack(F, A, BinaryFormat::Unknown, F.EntryKind);
  llvm::SmallPtrSet<const MedOp *, 8> ByteReads;
  for (const auto &B : F.Blocks)
    for (const auto &Op : B.Ops) {
      if (Op.Opcode == NdOp::CALL || Op.Opcode == NdOp::INDIR_CALL ||
          Op.Opcode == NdOp::INTRINSIC ||
          safety::detail::isAtomicMemoryAccess(Op.Opcode))
        return;
      if (Op.Opcode != NdOp::LOAD && Op.Opcode != NdOp::STORE)
        continue;
      const auto &Addr = Memory.address(Op.Inputs[0]);
      const auto Size =
          Op.Opcode == NdOp::LOAD ? Op.Output.Size : Op.Inputs[1].Size;
      // Include wider reads through a second reload of the same home, or
      // through that reload plus a field offset.
      const auto *Base = Memory.definition(Addr);
      bool Direct = true;
      if (Base && Base->Opcode == NdOp::INT_ADD && Base->Inputs[1].isConst()) {
        Direct = false;
        Base = Memory.definition(Base->Inputs[0]);
      }
      if (Base && Base->Opcode == NdOp::LOAD) {
        if (Direct && Size == 1 && plainAccess(Op)) {
          ByteReads.insert(Base);
        } else if (auto At = Stack.offset(Memory.address(Base->Inputs[0]))) {
          if (auto It = Homes.find(*At); It != Homes.end())
            It->second.Rejected = true;
        }
      }
      if (Op.Opcode != NdOp::STORE)
        continue;
      auto At = Stack.offset(Addr);
      if (!At) {
        // Require distinct origin evidence for a non-frame write. This
        // permits a second pointer argument, but proves no disjointness.
        if (!Entry.parameterIndex(Addr))
          return;
        continue;
      }
      auto It = Homes.lower_bound(*At);
      if (It != Homes.begin() && safety::detail::stackRangesOverlap(
                                     std::prev(It)->first, Word, *At, Size))
        return;
      if (It == Homes.end() ||
          !safety::detail::stackRangesOverlap(It->first, Word, *At, Size))
        continue;
      if (*At != It->first || Size != Word || !plainAccess(Op))
        return;
      auto &H = It->second;
      auto *Next = Memory.definition(Memory.stored(Op.Inputs[1]));
      if (H.Read || !Next || Next->Opcode != NdOp::INT_ADD ||
          Next->Inputs[0].Size != Word ||
          safety::detail::signedStackConstant(Next->Inputs[1]) != 1) {
        H.Rejected = true;
        continue;
      }
      auto *Read = Memory.definition(Next->Inputs[0]);
      if (!Read || Read->Opcode != NdOp::LOAD || !plainAccess(*Read) ||
          Stack.offset(Memory.address(Read->Inputs[0])) != At)
        return;
      H.Read = Read;
    }
  for (const auto &[At, H] : Homes)
    if (!H.Rejected && H.Read && ByteReads.contains(H.Read))
      Bytes.insert(H.Index);
}

static const MedBlock *byteScanBlock(const MedFunc &F, int Id) {
  if (size_t(Id) >= F.Blocks.size() || F.Blocks[Id].Id != Id ||
      F.Blocks[Id].isRuntimeEntry() || !F.Blocks[Id].ExceptionalSuccs.empty())
    return nullptr;
  return &F.Blocks[Id];
}

// An unoptimized scan can keep the base and the index in separate frame
// slots. Only the first visit proves the origin of the base. A later call
// can change memory: this identifies a type, never a substitutable value.
static std::optional<size_t>
indexedByteScan(const MedFunc &F, Arch A, ParameterMemory Memory,
                const EntryParameterValues &Entry) {
  if (F.SkippedSSA || F.Params.empty() || F.SourceTypeHint ||
      F.SourceParametersBound || F.Blocks.empty() ||
      (F.ExceptionMetadata && F.ExceptionMetadata->hasLanguageTable()))
    return {};
  const auto &Start = F.Blocks.front();
  if (Start.Succs.size() != 1 || !Start.Preds.empty() ||
      Start.isRuntimeEntry() || !Start.ExceptionalSuccs.empty())
    return {};
  const auto *Head = byteScanBlock(F, Start.Succs.front());
  if (!Head || Head->Preds.size() != 2 || Head->Succs.size() != 2 ||
      !llvm::is_contained(Head->Preds, Start.Id))
    return {};
  const auto *Latch =
      byteScanBlock(F, Head->Preds.front() == Start.Id ? Head->Preds.back()
                                                       : Head->Preds.front());
  if (!Latch || Latch->Succs.size() != 1 || Latch->Succs.front() != Head->Id ||
      llvm::none_of(Head->Succs, [&](int Next) {
        return Next == Latch->Id || llvm::is_contained(Latch->Preds, Next);
      }))
    return {};
  auto Barrier = [](const MedOp &Op) {
    return Op.Opcode == NdOp::CALL || Op.Opcode == NdOp::INDIR_CALL ||
           Op.Opcode == NdOp::INTRINSIC ||
           safety::detail::isAtomicMemoryAccess(Op.Opcode);
  };
  EntryStackOffsetProof Stack(F, A, BinaryFormat::Unknown, F.EntryKind);
  auto Slot = [&](const MedOp &Op) {
    return Stack.offset(Memory.address(Op.Inputs[0]));
  };
  // The sole non-frame read in the test is base[extended index].
  const MedOp *Sum = nullptr;
  llvm::SmallPtrSet<const MedOp *, 4> Loads;
  for (const auto &Op : Head->Ops) {
    if (Barrier(Op) || Op.Opcode == NdOp::STORE)
      return {};
    if (Op.Opcode != NdOp::LOAD)
      continue;
    if (Op.NumInputs != 1 || !plainAccess(Op))
      return {};
    if (Slot(Op)) {
      Loads.insert(&Op);
      continue;
    }
    if (Sum || Op.Output.Size != 1)
      return {};
    Sum = Memory.definition(Memory.address(Op.Inputs[0]));
    if (!Sum || Sum->Opcode != NdOp::INT_ADD || Sum->Output.Size != Memory.Word)
      return {};
  }
  if (!Sum)
    return {};
  auto *Base = Memory.definition(Sum->Inputs[0]);
  auto *Ext = Memory.definition(Sum->Inputs[1]);
  if (Loads.contains(Ext))
    std::swap(Base, Ext);
  if (!Loads.contains(Base) || Base->Output.Size != Memory.Word || !Ext ||
      (Ext->Opcode != NdOp::INT_SEXT && Ext->Opcode != NdOp::INT_ZEXT) ||
      Ext->Output.Size != Memory.Word)
    return {};
  const auto Width = Ext->Inputs[0].Size;
  if (!Width || Width >= Memory.Word)
    return {};
  // A narrower reload may first go through its register's zero-filled view.
  const ParameterMemory IndexMemory{Width, Memory.Defs};
  const auto *Index = Memory.definition(IndexMemory.stored(Ext->Inputs[0]));
  if (!Loads.contains(Index))
    return {};
  const auto BaseAt = *Slot(*Base), IndexAt = *Slot(*Index);
  const int64_t Word = Memory.Word;
  if (BaseAt > -Word || BaseAt % Word || IndexAt > -int64_t(Width) ||
      safety::detail::stackRangesOverlap(BaseAt, Word, IndexAt, Width))
    return {};

  std::optional<size_t> Parameter;
  bool Zero = false;
  for (const auto &Op : Start.Ops) {
    if (Barrier(Op))
      return {};
    if (Op.Opcode != NdOp::STORE)
      continue;
    if (!plainAccess(Op))
      return {};
    auto At = Slot(Op);
    if (!At)
      return {};
    const auto &V = Op.Inputs[1];
    if (safety::detail::stackRangesOverlap(*At, V.Size, BaseAt, Word)) {
      if (Parameter || *At != BaseAt || V.Size != Word)
        return {};
      Parameter = Entry.parameterIndex(V);
      if (!Parameter)
        return {};
    }
    if (safety::detail::stackRangesOverlap(*At, V.Size, IndexAt, Width)) {
      if (Zero || *At != IndexAt || V.Size != Width ||
          safety::detail::signedStackConstant(V) != 0)
        return {};
      Zero = true;
    }
  }
  if (!Parameter || !Zero)
    return {};

  // Require an in-place unit advance on the only back edge.
  Loads.clear();
  bool Advanced = false;
  for (const auto &Op : Latch->Ops) {
    if (Barrier(Op)) {
      if (Advanced)
        return {};
      Loads.clear();
    } else if (Op.Opcode == NdOp::LOAD && Op.NumInputs == 1 &&
               Op.Output.Size == Width && plainAccess(Op) &&
               Slot(Op) == IndexAt) {
      Loads.insert(&Op);
    } else if (Op.Opcode == NdOp::STORE) {
      if (Advanced || !plainAccess(Op) || Slot(Op) != IndexAt ||
          Op.Inputs[1].Size != Width)
        return {};
      const auto *Add = Memory.definition(Op.Inputs[1]);
      if (!Add || Add->Opcode != NdOp::INT_ADD ||
          safety::detail::signedStackConstant(Add->Inputs[1]) != 1 ||
          !Loads.contains(Memory.definition(Add->Inputs[0])))
        return {};
      Advanced = true;
    }
  }
  return Advanced ? Parameter : std::nullopt;
}

// At full word width, neither operand of base + i is distinguished by
// an extension. Require an independently counted frame word: initialized
// to zero, used in the test and advanced on the only back edge. This is
// entry type evidence, not permission to substitute any of the reloads.
static std::optional<size_t>
countedByteLoop(const MedFunc &F, const TargetRegInfo &TRI,
                ParameterMemory Memory, const EntryParameterValues &Entry) {
  if (F.SkippedSSA || F.Params.empty() || F.SourceTypeHint ||
      F.SourceParametersBound || F.Blocks.empty() ||
      (F.ExceptionMetadata && F.ExceptionMetadata->hasLanguageTable()))
    return {};
  const auto &Start = F.Blocks.front();
  if (!Start.Preds.empty() || Start.Succs.size() > 2 ||
      Start.isRuntimeEntry() || !Start.ExceptionalSuccs.empty())
    return {};
  const MedBlock *Init = nullptr, *Head = nullptr, *Latch = nullptr;
  for (int Id : Start.Succs) {
    auto *Pre = byteScanBlock(F, Id);
    if (!Pre || Pre->Preds.size() != 1 || Pre->Preds[0] != Start.Id ||
        Pre->Succs.size() != 1)
      continue;
    auto *Test = byteScanBlock(F, Pre->Succs[0]);
    if (!Test || Test->Preds.size() != 2 || Test->Succs.size() != 2 ||
        !llvm::is_contained(Test->Preds, Pre->Id) || Test->Ops.empty())
      continue;
    auto *Body =
        byteScanBlock(F, Test->Preds.front() == Pre->Id ? Test->Preds.back()
                                                        : Test->Preds.front());
    if (!Body || Body == Pre || Body == Test || Body->Preds.size() != 1 ||
        Body->Succs.size() != 1 || Body->Succs[0] != Test->Id)
      continue;
    auto *From = byteScanBlock(F, Body->Preds[0]);
    if (!From ||
        (From != Test &&
         (From->Preds.size() != 1 || From->Preds[0] != Test->Id ||
          From->Succs.size() != 1 || From->Succs[0] != Body->Id ||
          !From->Phis.empty() ||
          llvm::any_of(
              From->Ops,
              [](const auto &Op) { return Op.Opcode != NdOp::BRANCH; }))) ||
        !llvm::is_contained(Test->Succs, From == Test ? Body->Id : From->Id))
      continue;
    if (Head)
      return {};
    Init = Pre;
    Head = Test;
    Latch = Body;
  }
  if (!Head)
    return {};
  const auto &Branch = Head->Ops.back();
  if (Branch.Opcode != NdOp::COND_BR || Branch.NumInputs != 2)
    return {};
  const auto *Compare = Memory.definition(Branch.Inputs[1]);
  if (!Compare || (Compare->Opcode != NdOp::INT_LESS &&
                   Compare->Opcode != NdOp::INT_SLESS &&
                   Compare->Opcode != NdOp::INT_LESSEQUAL &&
                   Compare->Opcode != NdOp::INT_SLESSEQUAL))
    return {};

  const int64_t Word = Memory.Word;
  EntryStackOffsetProof Stack(F, TRI.TheArch, BinaryFormat::Unknown,
                              F.EntryKind);
  auto Slot = [&](const MedOp &Op) {
    return Stack.offset(Memory.address(Op.Inputs[0]));
  };
  auto OtherEffect = [](const MedOp &Op) {
    return Op.Opcode == NdOp::INDIR_CALL || Op.Opcode == NdOp::INTRINSIC ||
           safety::detail::isAtomicMemoryAccess(Op.Opcode);
  };
  llvm::SmallPtrSet<const MedOp *, 4> Reads;
  for (const auto &Op : Head->Ops) {
    if (OtherEffect(Op) || Op.Opcode == NdOp::STORE || Op.Opcode == NdOp::CALL)
      return {};
    if (Op.Opcode == NdOp::LOAD) {
      if (Op.NumInputs != 1 || !plainAccess(Op) || !Slot(Op))
        return {};
      if (Op.Output.Size == Word)
        Reads.insert(&Op);
    }
  }
  // The sole store in the body identifies the index.
  const MedOp *Store = nullptr, *Read = nullptr;
  for (const auto &Op : Latch->Ops) {
    if (OtherEffect(Op))
      return {};
    if (Op.Opcode == NdOp::STORE) {
      if (Store || !plainAccess(Op) || Op.Inputs[1].Size != Word)
        return {};
      Store = &Op;
    } else if (Op.Opcode == NdOp::LOAD) {
      if (!plainAccess(Op) || Op.NumInputs != 1)
        return {};
      if (!Slot(Op)) {
        if (Read || Op.Output.Size != 1)
          return {};
        Read = &Op;
      }
    }
  }
  if (!Read || !Store)
    return {};
  auto Counter = Slot(*Store);
  const auto *Step = Memory.definition(Store->Inputs[1]);
  if (!Counter || *Counter > -Word || *Counter % Word || !Step ||
      Step->Opcode != NdOp::INT_ADD ||
      safety::detail::signedStackConstant(Step->Inputs[1]) != 1)
    return {};
  auto Compared = [&](const MedVar &V) {
    auto *Op = Memory.definition(V);
    return Reads.contains(Op) && Slot(*Op) == Counter;
  };
  if (Compared(Compare->Inputs[0]) == Compared(Compare->Inputs[1]))
    return {};
  const auto *Sum = Memory.definition(Memory.address(Read->Inputs[0]));
  if (!Sum || Sum->Opcode != NdOp::INT_ADD || Sum->Output.Size != Word)
    return {};
  auto *Base = Memory.definition(Sum->Inputs[0]);
  auto *Index = Memory.definition(Sum->Inputs[1]);
  const auto *Old = Memory.definition(Step->Inputs[0]);
  Reads.clear();
  bool Scanned = false, Advanced = false;
  for (const auto &Op : Latch->Ops) {
    if (&Op == Read) {
      if (!Reads.contains(Base) || !Reads.contains(Index) || Reads.size() != 2)
        return {};
      if (Slot(*Base) == Counter)
        std::swap(Base, Index);
      if (Slot(*Index) != Counter || !Slot(*Base) || Slot(*Base) == Counter)
        return {};
      Scanned = true;
    } else if (&Op == Store) {
      if (!Scanned || !Reads.contains(Old) || Slot(*Old) != Counter)
        return {};
      Advanced = true;
    } else if (Op.Opcode == NdOp::CALL) {
      if (!Scanned || Advanced)
        return {};
      Reads.clear();
    } else if (Op.Opcode == NdOp::LOAD) {
      if (Op.Output.Size != Word ||
          (Scanned && (Slot(Op) != Counter || Advanced)))
        return {};
      Reads.insert(&Op);
    }
  }
  const int64_t BaseAt = *Slot(*Base);
  if (BaseAt > -Word || BaseAt % Word)
    return {};
  // Comparing against the pointer itself would not distinguish a
  // count from an end address.
  for (const auto &Op : Head->Ops)
    if (Op.Opcode == NdOp::LOAD && safety::detail::stackRangesOverlap(
                                       *Slot(Op), Op.Output.Size, BaseAt, Word))
      return {};

  // Before the first byte read, cross only register-only calls with
  // scalar operands independent of the local frame. An entry word
  // passed *by address* could be an output parameter instead.
  auto Scalar = [&](const MedVar &Arg) {
    const auto &V = Memory.stored(Arg);
    if (V.isConst())
      return true;
    const auto *D = Memory.definition(V);
    if (D && D->Opcode == NdOp::INT_AND && D->Inputs[1].isConst())
      D = Memory.definition(D->Inputs[0]);
    return D && D->Opcode == NdOp::INT_ZEXT && D->Inputs[0].Size < Word;
  };
  llvm::SmallPtrSet<const MedOp *, 4> KnownCalls;
  for (const auto &C : F.CallInfos) {
    if (C.BlockId != Start.Id && C.BlockId != Init->Id)
      continue;
    if (TRI.TheArch != Arch::ARM || C.IsIndirect || C.VarArgFixedCount >= 0 ||
        C.Args.size() > TRI.IntParamRegs.size() || C.Args.empty() ||
        !llvm::all_of(C.Args, Scalar))
      return {};
    const auto &Ops = C.BlockId == Start.Id ? Start.Ops : Init->Ops;
    if (size_t(C.OpIdx) >= Ops.size() || !C.StackArgumentOffsets.empty())
      return {};
    const auto &Call = Ops[C.OpIdx];
    if (Call.Opcode != NdOp::CALL || Call.IsTailCall || !Call.NumInputs ||
        !Call.Inputs[0].isConst() || Call.Inputs[0].ConstVal != C.TargetAddr ||
        !KnownCalls.insert(&Call).second)
      return {};
  }
  std::optional<size_t> Parameter;
  bool Zero = false;
  for (const auto *B : {&Start, Init})
    for (const auto &Op : B->Ops) {
      if (OtherEffect(Op))
        return {};
      if (Op.Opcode == NdOp::CALL && (Zero || !KnownCalls.contains(&Op)))
        return {};
      if (Op.Opcode != NdOp::STORE)
        continue;
      if (!plainAccess(Op))
        return {};
      auto At = Slot(Op);
      const auto &V = Op.Inputs[1];
      if (!At || (!V.isConst() && Stack.offset(V)))
        return {};
      if (safety::detail::stackRangesOverlap(*At, V.Size, BaseAt, Word)) {
        if (B != &Start || Parameter || *At != BaseAt || V.Size != Word)
          return {};
        Parameter = Entry.parameterIndex(V);
        if (!Parameter)
          return {};
      }
      if (safety::detail::stackRangesOverlap(*At, V.Size, *Counter, Word)) {
        if (B != Init || Zero || *At != *Counter || V.Size != Word ||
            safety::detail::signedStackConstant(V) != 0)
          return {};
        Zero = true;
      }
    }
  return Zero ? Parameter : std::nullopt;
}

// Infer the width of an integer cell from a read-modify-write through the
// same entry pointer. A store alone might be a pointer or a record copy.
static std::map<size_t, uint16_t>
integerCells(const MedFunc &F, const EntryParameterValues &Entry,
             ParameterMemory Memory) {
  if (F.SkippedSSA || F.Params.empty() || F.SourceTypeHint ||
      F.SourceParametersBound)
    return {};
  struct Use {
    uint16_t Width = 0;
    bool Mixed = false;
    bool Updated = false;
  };
  llvm::SmallVector<Use, 8> Uses(F.Params.size());
  for (const auto &B : F.Blocks)
    for (const auto &Op : B.Ops) {
      if (Op.Opcode != NdOp::LOAD && Op.Opcode != NdOp::STORE)
        continue;
      const auto &Addr = Memory.address(Op.Inputs[0]);
      auto Index = Entry.parameterIndex(Addr);
      if (!Index) {
        if (auto *D = Memory.definition(Addr);
            D && (D->Opcode == NdOp::INT_ADD || D->Opcode == NdOp::INT_SUB))
          for (unsigned I = 0; I != 2; ++I)
            if (auto Base = Entry.parameterIndex(Memory.address(D->Inputs[I])))
              Uses[*Base].Mixed = true;
        continue;
      }
      auto &U = Uses[*Index];
      const auto Size =
          Op.Opcode == NdOp::LOAD ? Op.Output.Size : Op.Inputs[1].Size;
      if ((Size != 1 && Size != 2 && Size != 4 && Size != 8) ||
          !plainAccess(Op) || (U.Width && U.Width != Size)) {
        U.Mixed = true;
        continue;
      }
      U.Width = Size;
      if (Op.Opcode != NdOp::STORE)
        continue;
      auto *Update = Memory.definition(Memory.stored(Op.Inputs[1]));
      if (!Update ||
          (Update->Opcode != NdOp::INT_XOR && Update->Opcode != NdOp::INT_OR &&
           Update->Opcode != NdOp::INT_AND))
        continue;
      for (unsigned I = 0; I != 2; ++I) {
        auto *Read = Memory.definition(Update->Inputs[I]);
        if (Read &&
            (Read->Opcode == NdOp::INT_RIGHT ||
             Read->Opcode == NdOp::INT_LEFT) &&
            Read->Inputs[1].isConst())
          Read = Memory.definition(Read->Inputs[0]);
        if (Read && Read->Opcode == NdOp::LOAD && Read->Output.Size == Size &&
            Entry.parameterIndex(Memory.address(Read->Inputs[0])) == Index)
          U.Updated = true;
      }
    }
  std::map<size_t, uint16_t> Cells;
  for (size_t I = 0; I < Uses.size(); ++I)
    if (Uses[I].Updated && !Uses[I].Mixed)
      Cells.emplace(I, Uses[I].Width);
  return Cells;
}

// A byte access alone could be a record field. Require a cursor that
// starts at the entry parameter and advances by one on every latch.
// This is evidence for a byte pointer, not for a string or array extent.
static std::set<size_t>
byteCursorParameters(const MedFunc &F, unsigned Word,
                     const EntryParameterValues &Entry,
                     const std::map<ValueKey, const MedOp *> &Defs) {
  if (F.SkippedSSA || F.Params.empty() || F.SourceTypeHint ||
      F.SourceParametersBound)
    return {};
  const ParameterMemory Memory{Word, Defs};
  auto Definition = [&](const MedVar &V) { return Memory.definition(V); };
  auto Uncopy = [&](const MedVar &V) -> const MedVar & {
    if (auto *Op = Definition(V); Op && Op->Opcode == NdOp::COPY &&
                                  V.Size == Word && Op->Inputs[0].Size == Word)
      return Op->Inputs[0];
    return V;
  };
  auto StepBase = [&](const MedVar &V, int Offset) -> const MedVar * {
    auto *Op = Definition(V);
    if (!Op || V.Size != Word || Op->Opcode != NdOp::INT_ADD ||
        Op->Inputs[0].Size != Word ||
        safety::detail::signedStackConstant(Op->Inputs[1]) != Offset)
      return nullptr;
    return &Op->Inputs[0];
  };
  std::map<ValueKey, const PhiNode *> Joins;
  for (const auto &Block : F.Blocks)
    for (const auto &Phi : Block.Phis)
      if (!Phi.ExceptionalEntry && Phi.Output.Size == Word &&
          Phi.Args.size() >= 2)
        Joins.emplace(ValueKey{Phi.Output.Id, Phi.Output.SSAVer}, &Phi);

  auto Join = [&](const MedVar &V) -> const PhiNode * {
    if (V.Size != Word || (V.Kind != MedVar::Reg && V.Kind != MedVar::Temp))
      return nullptr;
    auto It = Joins.find({V.Id, V.SSAVer});
    return It != Joins.end() && It->second->Output == V ? It->second : nullptr;
  };
  llvm::DenseMap<const PhiNode *, size_t> Cursors;
  for (const auto &[Key, Phi] : Joins) {
    std::optional<size_t> Seed;
    auto Advances = [&](const MedVar &V) {
      auto *Base = StepBase(Uncopy(V), 1);
      return Base && *Base == Phi->Output;
    };
    auto Accept = [&](const auto &Arm) {
      const auto &V = Uncopy(Arm.second);
      if (auto P = Entry.parameterIndex(V)) {
        if (Seed)
          return false;
        Seed = P;
        return true;
      }
      if (Advances(V))
        return true;
      // Several paths can advance the same cursor before a shared latch.
      const auto *Latch = Join(V);
      return Latch && llvm::all_of(Latch->Args, [&](const auto &A) {
               return Advances(A.second);
             });
    };
    if (llvm::all_of(Phi->Args, Accept) && Seed)
      Cursors.try_emplace(Phi, *Seed);
  }
  if (Cursors.empty())
    return {};
  std::set<size_t> Bytes, Conflicts;
  for (const auto &Block : F.Blocks)
    for (const auto &Op : Block.Ops) {
      if (Op.Opcode != NdOp::LOAD && Op.Opcode != NdOp::STORE)
        continue;
      const auto Size =
          Op.Opcode == NdOp::LOAD ? Op.Output.Size : Op.Inputs[1].Size;
      const auto *Address = &Memory.address(Op.Inputs[0]);
      const bool Byte =
          Size == 1 && Op.MemoryAddressSpace == NdMemoryAddressSpace::Default &&
          !x86NativeMemoryHasSegmentOffset(Op);
      if (!Byte) {
        // A wider field at a constant displacement is also evidence
        // against a homogeneous byte span.
        if (auto *Add = Definition(*Address);
            Add && Add->Opcode == NdOp::INT_ADD && Add->Inputs[1].isConst())
          Address = &Add->Inputs[0];
        if (auto P = Entry.parameterIndex(Uncopy(*Address)))
          Conflicts.insert(*P);
      }
      // Both *++p and the postincrement form *(next - 1) are byte uses.
      if (const auto *Next = StepBase(*Address, -1))
        Address = Next;
      if (const auto *Base = StepBase(*Address, 1))
        Address = Base;
      if (auto Cursor = Cursors.find(Join(*Address)); Cursor != Cursors.end())
        (Byte ? Bytes : Conflicts).insert(Cursor->second);
    }
  for (size_t P : Conflicts)
    Bytes.erase(P);
  return Bytes;
}
} // namespace

static void inferParamTypes(MedFunc &Func, const TargetRegInfo &TRI,
                            const EntryParameterValues &EntryValues) {
  std::map<ValueKey, const MedOp *> DefMap;
  bool HasByteAccess = false, HasUnitStep = false, HasIndexStep = false,
       HasCellStore = false, HasBitUpdate = false;
  for (const auto &Blk : Func.Blocks)
    for (const auto &Op : Blk.Ops) {
      if (Op.Output.Id >= 0 && Op.Output.Size > 0)
        DefMap[{Op.Output.Id, Op.Output.SSAVer}] = &Op;
      HasByteAccess |= (Op.Opcode == NdOp::LOAD && Op.Output.Size == 1) ||
                       (Op.Opcode == NdOp::STORE && Op.Inputs[1].Size == 1);
      HasCellStore |= Op.Opcode == NdOp::STORE && !Op.Inputs[1].isConst();
      HasBitUpdate |= Op.Opcode == NdOp::INT_XOR || Op.Opcode == NdOp::INT_OR ||
                      Op.Opcode == NdOp::INT_AND;
      if (Op.Opcode == NdOp::INT_ADD && Op.Inputs[1].isConst() &&
          Op.Inputs[1].ConstVal == 1) {
        HasUnitStep |= Op.Output.Size == TRI.PointerSize;
        HasIndexStep |= Op.Output.Size < TRI.PointerSize;
      }
    }

  ParameterMemory Memory{TRI.PointerSize, DefMap};
  auto ByteCursors =
      HasByteAccess && HasUnitStep
          ? byteCursorParameters(Func, TRI.PointerSize, EntryValues, DefMap)
          : std::set<size_t>{};
  if (HasByteAccess && HasUnitStep)
    findHomeCursors(Func, TRI.TheArch, Memory, EntryValues, ByteCursors);
  if (HasByteAccess && HasIndexStep && HasCellStore)
    if (auto Index = indexedByteScan(Func, TRI.TheArch, Memory, EntryValues))
      ByteCursors.insert(*Index);
  if (HasByteAccess && HasUnitStep && HasCellStore)
    if (auto Index = countedByteLoop(Func, TRI, Memory, EntryValues))
      ByteCursors.insert(*Index);
  const auto Cells = HasCellStore && HasBitUpdate
                         ? integerCells(Func, EntryValues, Memory)
                         : std::map<size_t, uint16_t>{};
  std::set<size_t> PtrParameters = ByteCursors;
  for (const auto &[Index, Width] : Cells)
    PtrParameters.insert(Index);
  std::set<size_t> RawAddressParameters;
  for (const auto &Value : x86PhysicalAddressInputValues(Func))
    if (auto Index = EntryValues.parameterIndex(Value))
      RawAddressParameters.insert(*Index);
  // An x86 access's index is the offset into what its base points to.
  std::set<size_t> IndexParameters;
  for (const auto &Value : x86AddressIndexValues(Func))
    if (auto Index = EntryValues.parameterIndex(Value))
      IndexParameters.insert(*Index);
  const MedByteTableIndices TableIndices(Func);
  auto recordAddressLiveIns = [&](const MedOp &Read, const MedVar &AddrVar,
                                  std::set<size_t> &Roles) {
    if (auto Index = EntryValues.parameterIndex(AddrVar))
      Roles.insert(*Index);
    if (AddrVar.Kind != MedVar::Temp || AddrVar.Id < 0)
      return;
    auto Dit = DefMap.find({AddrVar.Id, AddrVar.SSAVer});
    if (Dit == DefMap.end() || Dit->second->Opcode != NdOp::INT_ADD ||
        Dit->second->NumInputs < 2)
      return;
    for (uint8_t I = 0; I < Dit->second->NumInputs; ++I) {
      const auto &Input = Dit->second->Inputs[I];
      if (TableIndices.isIndex(Read, Input))
        continue;
      // A reloaded index added to a base address isn't a pointer. Only
      // extend a spill through a plain constant field displacement.
      if (Input.Kind == MedVar::Temp &&
          (Dit->second->NumInputs != 2 ||
           !safety::detail::signedStackConstant(Dit->second->Inputs[1 - I])))
        continue;
      if (auto Index = EntryValues.parameterIndex(Input))
        Roles.insert(*Index);
    }
  };
  for (const auto &Blk : Func.Blocks) {
    for (const auto &Op : Blk.Ops) {
      if (visitOriginalMemoryPointerInputs(
              Op, DefMap, [&](const MedVar &Address) {
                recordAddressLiveIns(Op, Address, PtrParameters);
              }))
        continue;
      if (Op.Opcode == NdOp::INDIR_BR || Op.Opcode == NdOp::INDIR_CALL) {
        if (Op.NumInputs >= 1)
          if (auto Index = EntryValues.parameterIndex(Op.Inputs[0]))
            PtrParameters.insert(*Index);
      }
      const MedVar *MemoryAddress = nullptr;
      if ((Op.Opcode == NdOp::LOAD || Op.Opcode == NdOp::STORE ||
           Op.Opcode == NdOp::ATOMIC_XCHG || Op.Opcode == NdOp::ATOMIC_ADD ||
           Op.Opcode == NdOp::ATOMIC_CMPXCHG) &&
          Op.NumInputs >= 1)
        MemoryAddress = &Op.Inputs[0];
      else if (Op.Opcode == NdOp::INTRINSIC && Op.NumInputs >= 2 &&
               Op.Inputs[0].isConst() &&
               intrinsicSupportsMemoryAddressSpace(
                   static_cast<Intrinsic>(Op.Inputs[0].ConstVal)) &&
               !isX86StringIntrinsic(
                   static_cast<Intrinsic>(Op.Inputs[0].ConstVal)))
        MemoryAddress = &Op.Inputs[1];
      if (MemoryAddress) {
        recordAddressLiveIns(Op, *MemoryAddress,
                             Op.MemoryAddressSpace ==
                                         NdMemoryAddressSpace::Default &&
                                     !x86NativeMemoryHasSegmentOffset(Op)
                                 ? PtrParameters
                                 : RawAddressParameters);
      }
    }
  }

  // An omitted callee has no node in the forwarding graph. Propagate a
  // proven pointer slot only through an unchanged entry value, subject to
  // the same raw-address and index exclusions as a local load.
  for (const MedCallInfo &Call : Func.CallInfos) {
    const auto &Type = Call.SourceCalleeType;
    if (Call.IsIndirect || !Type || Type->ParamTypes.size() != Call.Args.size())
      continue;
    for (size_t I = 0; I != Call.Args.size(); ++I)
      if (const auto &Param = Type->ParamTypes[I];
          Param && Param->Kind == NdTypeKind::Ptr &&
          Param->Size == TRI.PointerSize)
        if (auto Index = EntryValues.parameterIndex(Call.Args[I]))
          PtrParameters.insert(*Index);
  }

  Func.TypedParams.clear();
  for (size_t PI = 0; PI < Func.Params.size(); ++PI) {
    const auto &MP = Func.Params[PI];
    MedTypedParam TP;
    TP.Name = "arg" + std::to_string(PI);
    const auto Scalar = MP.RegOff == kNoParamReg
                            ? Func.FPParamScalarBytes.end()
                            : Func.FPParamScalarBytes.find(MP.RegOff);
    if (PtrParameters.count(PI) && !RawAddressParameters.count(PI) &&
        !IndexParameters.count(PI) && !TRI.isFrameOrLinkReg(MP.RegOff)) {
      const auto Cell = Cells.find(PI);
      TypeRef Element;
      if (ByteCursors.contains(PI)) {
        if (Cell == Cells.end() || Cell->second == 1)
          Element = NdType::makeInt(1, false);
      } else if (Cell != Cells.end())
        Element = NdType::makeInt(Cell->second, false);
      TP.Type = NdType::makePtr(Element);
      TP.Type->Size = TRI.PointerSize;
    } else if (isPowerPC(TRI.TheArch) && TRI.isVectorReg(MP.RegOff))
      TP.Type = ppc::byteVectorType();
    else if (Scalar != Func.FPParamScalarBytes.end())
      TP.Type = NdType::makeFloat(Scalar->second);
    // A scalar a vector register carries is a float of its width, as the
    // ABI passes it there (MedLLVMEmitter's fpAbiType): declared an integer
    // it would arrive in an integer register.  The code's integer uses of
    // it reinterpret its bits.
    else if (MP.RegOff != kNoParamReg &&
             (TRI.isVectorReg(MP.RegOff) || TRI.isFPArgReg(MP.RegOff)) &&
             (MP.Size == 4 || MP.Size == 8))
      TP.Type = NdType::makeFloat(MP.Size);
    else
      TP.Type = NdType::makeInt(MP.Size);
    Func.TypedParams.push_back(TP);
  }
}

//===----------------------------------------------------------------------===//
// Local variable type inference
//===----------------------------------------------------------------------===//

static bool isFloatOp(NdOp Opc) {
  return Opc == NdOp::FLOAT_ADD || Opc == NdOp::FLOAT_SUB ||
         Opc == NdOp::FLOAT_MULT || Opc == NdOp::FLOAT_DIV ||
         Opc == NdOp::FLOAT_FMA || Opc == NdOp::FLOAT_NEG ||
         Opc == NdOp::FLOAT_SQRT || Opc == NdOp::FLOAT_ABS ||
         Opc == NdOp::FLOAT_CEIL || Opc == NdOp::FLOAT_FLOOR ||
         Opc == NdOp::FLOAT_MIN || Opc == NdOp::FLOAT_MAX ||
         Opc == NdOp::FLOAT_MINNUM || Opc == NdOp::FLOAT_MAXNUM;
}

static void inferLocalTypes(MedFunc &Func) {
  std::set<int64_t> FloatStackOffs;
  for (const auto &Blk : Func.Blocks) {
    for (const auto &Op : Blk.Ops) {
      if (!isFloatOp(Op.Opcode))
        continue;
      for (uint8_t I = 0; I < Op.NumInputs; ++I) {
        if (Op.Inputs[I].Kind == MedVar::Stack)
          FloatStackOffs.insert(Op.Inputs[I].StackOff);
      }
      if (Op.Output.Kind == MedVar::Stack)
        FloatStackOffs.insert(Op.Output.StackOff);
    }
  }

  Func.TypedLocals.clear();
  for (const auto &ML : Func.Locals) {
    MedTypedLocal TL;
    TL.Name = ML.display();
    TL.StackOff = ML.StackOff;
    if (FloatStackOffs.count(ML.StackOff))
      TL.Type = NdType::makeFloat(ML.Size > 0 ? ML.Size : 4);
    else
      TL.Type = NdType::makeInt(ML.Size > 0 ? ML.Size : 4);
    Func.TypedLocals.push_back(TL);
  }
}

//===----------------------------------------------------------------------===//
// Entry point
//===----------------------------------------------------------------------===//

namespace {
struct SourceStackSeeds {
  size_t Position = 0;
  int64_t Headroom = 0;
  int MaximumId = 0;
  std::vector<MedOp> Operations;
};

// A declared incoming stack value also initializes the bytes reached through
// entry SP. Binding only generic Param uses leaves raw LOADs disconnected from
// that value. Publish ordinary MedIR stores once, so both source backends and
// later alias-aware passes observe the same initialization and later writes.
std::optional<SourceStackSeeds>
sourceStackSeeds(const MedFunc &Func, Arch Architecture,
                 const TargetRegInfo &TRI,
                 const std::vector<SourceABIParameter> &Parameters,
                 const std::optional<std::set<uint64_t>> &Observed) {
  SourceStackSeeds Seeds;
  if (Func.SourceParametersBound ||
      std::none_of(Parameters.begin(), Parameters.end(), [](const auto &P) {
        return P.Location.Kind == SourceABICarrierKind::Stack;
      }))
    return Seeds;
  if (Func.SkippedSSA || Func.Blocks.empty() ||
      !Func.Blocks.front().Preds.empty())
    return std::nullopt;
  std::optional<MedVar> Stack;
  bool Ambiguous = false;
  bool MemoryObserved = !Func.CallInfos.empty();
  int MaximumId = 0;
  auto Visit = [&](const MedVar &Value) {
    if (!Value.isConst())
      MaximumId = std::max(MaximumId, Value.Id);
    if (Value.Kind == MedVar::Reg && Value.RegOff == TRI.StackPointer &&
        Value.Size == TRI.PointerSize && Value.SSAVer == 0) {
      Ambiguous |= Stack && *Stack != Value;
      Stack = Value;
    }
  };
  for (const auto &Block : Func.Blocks) {
    MemoryObserved |= !Block.ExceptionalSuccs.empty();
    for (const auto &Phi : Block.Phis) {
      Visit(Phi.Output);
      for (const auto &[Pred, Value] : Phi.Args)
        Visit(Value);
      if (Phi.ExceptionalEntry)
        Visit(*Phi.ExceptionalEntry);
    }
    for (const auto &Op : Block.Ops) {
      // A raw read can alias an incoming home even through another input.
      // Calls, indirect transfers and unqualified intrinsics retain their
      // memory initialization regardless of the explicit SP use proof.
      MemoryObserved |=
          Op.Opcode == NdOp::LOAD ||
          (Op.Opcode == NdOp::STORE && !Op.PrologueSave) ||
          Op.Opcode == NdOp::ATOMIC_XCHG || Op.Opcode == NdOp::ATOMIC_ADD ||
          Op.Opcode == NdOp::ATOMIC_CMPXCHG || Op.Opcode == NdOp::CALL ||
          Op.Opcode == NdOp::INDIR_CALL || Op.Opcode == NdOp::INDIR_BR ||
          Op.MemoryOrdering != NdMemoryOrdering::None ||
          Op.MemoryAddressSpace != NdMemoryAddressSpace::Default;
      if (Op.Opcode == NdOp::INTRINSIC) {
        const auto Id = Op.NumInputs && Op.Inputs[0].isConst()
                            ? static_cast<Intrinsic>(Op.Inputs[0].ConstVal)
                            : Intrinsic::None;
        MemoryObserved |=
            !Op.NumInputs || Op.Inputs[0].ConstVal != unsigned(Id) ||
            isX86FPStateMemoryIntrinsic(Id) ||
            !x86FPStateShapeIsValid(Id, x86FPStateMedShape(Op, Architecture));
      }
      Visit(Op.Output);
      for (const auto &Output : Op.IntrinsicOutputs)
        Visit(Output);
      for (unsigned I = 0; I < Op.NumInputs; ++I)
        Visit(Op.Inputs[I]);
    }
  }
  for (const auto &Call : Func.CallInfos)
    for (const auto &Argument : Call.Args)
      Visit(Argument);
  for (const auto &Clobber : Func.CallClobbers) {
    Visit(Clobber.Value);
    Visit(Clobber.PreservedInput);
  }
  if (Ambiguous ||
      Parameters.size() >
          static_cast<size_t>(std::numeric_limits<int>::max() - MaximumId))
    return std::nullopt;
  Seeds.MaximumId = MaximumId;
  for (const auto &Op : Func.Blocks.front().Ops) {
    if (Op.Opcode != NdOp::COPY || Op.NumInputs != 1 ||
        Op.Output != Op.Inputs[0])
      break;
    ++Seeds.Position;
  }
  // A body already expressed entirely through Param values has no remaining
  // entry-SP memory to initialize.
  if (!Stack)
    return Seeds;
  // Generic recovery may already have replaced every incoming stack read
  // with a Param. With no remaining memory observer or escaping SP, emitting
  // stores here would invent a source dependency on the physical stack.
  if (!MemoryObserved && Observed && !Observed->count(TRI.StackPointer))
    return Seeds;

  // A declaration initializes only its own bytes. In particular, a raw
  // eight-byte home read cannot be supplied by a four-byte parameter and
  // uninitialized padding. Generic Param slices are checked by the binder;
  // check the corresponding raw memory views through the shared stack proof.
  std::vector<std::pair<int64_t, int64_t>> Ranges;
  for (const auto &Parameter : Parameters) {
    const auto &Location = Parameter.Location;
    if (Location.Kind == SourceABICarrierKind::Stack)
      Ranges.emplace_back(Location.EntryStackOffset,
                          Location.EntryStackOffset + Location.ValueBytes);
  }
  std::sort(Ranges.begin(), Ranges.end());
  size_t RangeCount = 0;
  for (const auto Range : Ranges) {
    if (RangeCount && Ranges[RangeCount - 1].second >= Range.first)
      Ranges[RangeCount - 1].second =
          std::max(Ranges[RangeCount - 1].second, Range.second);
    else
      Ranges[RangeCount++] = Range;
  }
  Ranges.resize(RangeCount);
  std::vector<MedVar> Loads{*Stack};
  std::vector<uint16_t> Widths{0};
  for (const auto &Block : Func.Blocks)
    for (const auto &Op : Block.Ops)
      if (Op.Opcode == NdOp::LOAD && Op.NumInputs == 1 && Op.Output.Size &&
          Op.MemoryAddressSpace == NdMemoryAddressSpace::Default) {
        Loads.push_back(Op.Inputs[0]);
        Widths.push_back(Op.Output.Size);
      }
  // This binder has no loader format; do not add format-specific alignment
  // assumptions to the address proof.
  const auto Offsets = entryStackOffsets(Func, Loads, Architecture,
                                         BinaryFormat::Unknown, Func.EntryKind);
  // Authenticate the entry value before publishing stores through it. Merely
  // seeing an SSA-zero register at SP does not establish the entry seed.
  if (Offsets.empty() || Offsets.front() != 0)
    return std::nullopt;
  for (size_t I = 1; I < Offsets.size(); ++I) {
    if (!Offsets[I])
      continue;
    const int64_t Begin = *Offsets[I];
    if (Begin > std::numeric_limits<int64_t>::max() - Widths[I])
      return std::nullopt;
    const int64_t End = Begin + Widths[I];
    const auto Range = std::lower_bound(
        Ranges.begin(), Ranges.end(), Begin,
        [](const auto &Span, int64_t Offset) { return Span.second <= Offset; });
    if (Range == Ranges.end() || Range->first >= End)
      continue;
    if (Range->first > Begin || Range->second < End)
      return std::nullopt;
  }
  for (size_t I = 0; I < Parameters.size(); ++I) {
    const auto &Location = Parameters[I].Location;
    if (Location.Kind != SourceABICarrierKind::Stack)
      continue;
    MedVar Parameter;
    Parameter.Kind = MedVar::Param;
    Parameter.TheArch = Architecture;
    Parameter.Id = static_cast<int>(I);
    Parameter.RegOff = kNoParamReg;
    Parameter.Size = Location.ValueBytes;
    MedOp Address;
    Address.Opcode = NdOp::INT_ADD;
    Address.Addr = Func.Entry;
    Address.Output.Kind = MedVar::Temp;
    Address.Output.TheArch = Architecture;
    Address.Output.Id = ++Seeds.MaximumId;
    Address.Output.SSAVer = 1;
    Address.Output.Size = TRI.PointerSize;
    Address.addInput(*Stack);
    Address.addInput(MedVar::makeConst(Location.EntryStackOffset,
                                       TRI.PointerSize,
                                       ConstantAddressProvenance::Scalar));
    MedOp Store;
    Store.Opcode = NdOp::STORE;
    Store.Addr = Func.Entry;
    Store.addInput(Address.Output);
    Store.addInput(Parameter);
    Seeds.Headroom = std::max(Seeds.Headroom,
                              Location.EntryStackOffset + Location.ValueBytes);
    Seeds.Operations.push_back(std::move(Address));
    Seeds.Operations.push_back(std::move(Store));
  }
  return Seeds;
}
} // namespace

void inferMedTypes(MedFunc &Func, Arch TheArch,
                   const std::map<va_t, uint16_t> *CalleeFloatReturns) {
  const auto &TRI = getTargetRegInfo(TheArch);
  // Callers that read the whole vector register have settled what a function
  // returns there (MedFunc::ReturnsVectorRegister), which its body shows as a
  // scalar at most.  On PowerPC the body shows it.
  if (isPowerPC(TheArch) || !Func.ReturnsVectorRegister || !Func.ReturnType) {
    bool ReturnViaX87 = false;
    Func.ReturnType =
        inferReturnType(Func, TRI, TheArch, ReturnViaX87,
                        Func.DefinedReturnBytes, CalleeFloatReturns);
    Func.FPReturnViaX87 = ReturnViaX87;
    if (isPowerPC(TheArch))
      Func.ReturnsVectorRegister = Func.ReturnType->Kind == NdTypeKind::Vector;
  }
  inferParamTypes(Func, TRI, EntryParameterValues(Func, TRI));
  inferLocalTypes(Func);

  if (!Func.SourceTypeHint)
    return;
  SourceFunctionTypeHint Hint = *Func.SourceTypeHint;
  std::string Diagnostic;
  if ((!Hint.HasExplicitABI &&
       !assignDarwinObjCSourceABI(Hint, TheArch, Diagnostic)) ||
      Hint.Architecture != TheArch || !validateSourceABI(Hint, Diagnostic) ||
      // Call lowering owns the hidden result-buffer writes. Entry projection
      // has no proof relating writes through incoming x8 to a logical return.
      Hint.ReturnLocation.Kind == SourceABICarrierKind::IndirectResultPointer ||
      hasIndirectSourceParameters(Hint) ||
      !Func.MutableStackParamHomes.empty()) {
    Func.SourceTypeHint.reset();
    return;
  }

  const auto Parameters = sourceABIParameters(Hint);
  if (Func.AArch64SVEContextRestore && Parameters.empty() &&
      Hint.ReturnType->Kind == NdTypeKind::Void) {
    // A naked continuation uses the physical register bank. The registers
    // read by its assembly do not require C parameter bindings. Do not
    // promote them again when a BL forwards the bank to a boot helper.
    Func.ExactRegisterParameters = true;
    Func.Params.clear();
    Func.TypedParams.clear();
    Func.ReturnType = Hint.ReturnType;
    Func.DefinedReturnBytes = 0;
    Func.SourceTypeHint = std::move(Hint);
    Func.SourceParametersBound = true;
    return;
  }
  auto RegisterParameter = [&](uint64_t Register) -> int {
    for (size_t I = 0; I < Parameters.size(); ++I) {
      const auto &L = Parameters[I].Location;
      if (L.Kind != SourceABICarrierKind::Stack && L.RegisterOffset == Register)
        return static_cast<int>(I);
    }
    return -1;
  };
  auto StackParameter = [&](int64_t Offset, uint16_t Bytes) -> int {
    for (size_t I = 0; I < Parameters.size(); ++I) {
      const auto &L = Parameters[I].Location;
      if (L.Kind == SourceABICarrierKind::Stack &&
          Offset >= L.EntryStackOffset &&
          Offset - L.EntryStackOffset + Bytes <= L.ValueBytes)
        return static_cast<int>(I);
    }
    return -1;
  };
  // Generic stack recovery uses pointer-sized slots and can place multiple
  // Apple arm64 scalar arguments in one slot. Rebind each actual byte range,
  // never the old slot index as if it were a source argument index.
  const auto IntegerLayout =
      TRI.integerArgumentLayout(Func.CC == CallingConv::Win64);
  const int RegisterCount = static_cast<int>(IntegerLayout.Registers.size());
  const int64_t StackBase = IntegerLayout.EntryStackBase;
  struct Rewrite {
    MedOp *Op;
    uint8_t Input;
    MedVar Parameter;
    std::optional<uint64_t> SliceOffset;
    uint16_t PrefixBytes = 0;
  };
  std::vector<Rewrite> Rewrites;
  bool Valid = true;
  const auto Observed = observedMedSourceEntryRegisters(Func, Hint);
  // A naked save reads the vector bank as machine state, not as extra
  // C arguments. Only the validated one-pointer context declaration can
  // claim this exception. Keep checking every incoming integer carrier.
  const bool PhysicalVectors =
      Func.AArch64SVEContextRestore && TheArch == Arch::AArch64 &&
      Hint.ReturnType->Kind == NdTypeKind::Void && Parameters.size() == 1 &&
      Parameters.front().Type->Kind == NdTypeKind::Ptr &&
      Parameters.front().Location.Kind != SourceABICarrierKind::Stack &&
      TRI.regToArgIdx(Parameters.front().Location.RegisterOffset) == 0;
  const auto sourceInput = [&](uint64_t Reg) {
    return (!Observed || Observed->count(Reg)) &&
           !(PhysicalVectors && TRI.isFPArgReg(Reg));
  };
  bool HasGenericStack = false;
  for (const auto &P : Func.Params)
    HasGenericStack |= P.RegOff == kNoParamReg;
  for (const auto &P : Func.Params)
    if (P.Id >= 0 && P.RegOff != kNoParamReg &&
        RegisterParameter(P.RegOff) < 0 && !HasGenericStack &&
        sourceInput(P.RegOff))
      Valid = false;
  for (auto &Block : Func.Blocks) {
    for (auto &Op : Block.Ops) {
      for (uint8_t K = 0; K < Op.NumInputs; ++K) {
        const auto &Old = Op.Inputs[K];
        const bool EntryRegister =
            Old.Kind == MedVar::Reg && Old.SSAVer == 0 &&
            Old.RegOff != kNoParamReg &&
            IntegerLayout.registerIndex(Old.RegOff) < 0 &&
            std::find(TRI.FPParamRegs.begin(), TRI.FPParamRegs.end(),
                      Old.RegOff) == TRI.FPParamRegs.end();
        if (Old.Kind != MedVar::Param && !EntryRegister)
          continue;
        if (Func.SourceParametersBound) {
          if (Old.Kind == MedVar::Param)
            Valid &=
                Old.Id >= 0 && static_cast<size_t>(Old.Id) < Parameters.size();
          continue;
        }
        int Index = -1;
        uint16_t Bytes = Old.Size;
        int64_t Offset = 0;
        bool Slice = false;
        if (Old.RegOff != kNoParamReg) {
          Index = RegisterParameter(Old.RegOff);
        } else if (Old.Id >= RegisterCount && Old.Id <= RegisterCount + 512) {
          Offset = StackBase + static_cast<int64_t>(Old.Id - RegisterCount) *
                                   IntegerLayout.SlotBytes;
          if (K == 0 && Op.Opcode == NdOp::SUBBYTES && Op.NumInputs == 2 &&
              Op.Inputs[1].isConst() && Op.Inputs[1].ConstVal <= 8) {
            Bytes = Op.Output.Size;
            const auto Lane = Op.Inputs[1].ConstVal;
            if (Lane + Bytes > Old.Size) {
              Valid = false;
              continue;
            }
            Offset +=
                archLittleEndian(TheArch) ? Lane : Old.Size - Bytes - Lane;
            Slice = true;
          }
          if (!Slice && !archLittleEndian(TheArch) &&
              Bytes < IntegerLayout.SlotBytes)
            Offset += IntegerLayout.SlotBytes - Bytes;
          Index = StackParameter(Offset, Bytes);
        }
        if (Index < 0 || !Bytes) {
          // Generic SSA retains non-ABI live-ins as physical registers. They
          // are unrelated locals unless the explicit source declaration owns
          // this exact carrier; leave them for the ordinary source-flow proof
          // instead of mistaking every preserved register for a parameter.
          if (!EntryRegister)
            Valid = false;
          continue;
        }
        const auto &L = Parameters[Index].Location;
        MedVar Parameter = Old;
        Parameter.Kind = MedVar::Param;
        Parameter.Id = Index;
        Parameter.RegOff = L.Kind == SourceABICarrierKind::Stack
                               ? kNoParamReg
                               : L.RegisterOffset;
        Parameter.Size = L.ValueBytes;
        std::optional<uint64_t> SliceOffset;
        uint16_t PrefixBytes = 0;
        if (Slice) {
          const auto At = static_cast<uint64_t>(Offset - L.EntryStackOffset);
          SliceOffset =
              archLittleEndian(TheArch) ? At : L.ValueBytes - Bytes - At;
        } else if (Bytes != L.ValueBytes) {
          // A narrow physical-register view may be a separate low-word SSA
          // live-in. Preserve that view for the existing source-flow proof;
          // this pass has no operation in which to insert its byte slice.
          if (EntryRegister && Bytes < L.ValueBytes)
            continue;
          if (!EntryRegister && K == 0 && Op.Opcode == NdOp::COPY &&
              Op.NumInputs == 1)
            SliceOffset = 0;
          else if (!EntryRegister && L.Kind == SourceABICarrierKind::Stack &&
                   Offset == L.EntryStackOffset && Bytes < L.ValueBytes &&
                   Parameters[Index].Type->Kind == NdTypeKind::Int)
            // Generic stack recovery can retain differently sized Param
            // operands for the same slot. Keep the consumer's original width
            // through an explicit slice, including sign/zero extensions.
            PrefixBytes = Bytes;
          else
            Valid = false;
        }
        Rewrites.push_back({&Op, K, Parameter, SliceOffset, PrefixBytes});
      }
    }
    for (const auto &Phi : Block.Phis)
      for (const auto &[Pred, Arg] : Phi.Args)
        if (Arg.Kind == MedVar::Param && !Func.SourceParametersBound)
          Valid = false; // Incoming slot PHIs require explicit range tracking.
  }
  // Check observed register live-ins rather than synthesized generic ABI
  // placeholders: the latter can be created by stack recovery for unused GPRs.
  // A stale entry seed can also outlive the operation that originally read it.
  // Only actual SSA uses (including PHIs and recovered call arguments) make
  // that seed evidence of an incoming parameter.
  std::set<std::pair<int, int>> UsedRegisters;
  auto RecordUse = [&](const MedVar &V) {
    if (V.Kind == MedVar::Reg)
      UsedRegisters.emplace(V.Id, V.SSAVer);
  };
  for (const auto &Block : Func.Blocks) {
    for (const auto &Op : Block.Ops) {
      const bool Seed = Op.Opcode == NdOp::COPY && Op.NumInputs == 1 &&
                        Op.Output == Op.Inputs[0] &&
                        Op.MemoryOrdering == NdMemoryOrdering::None &&
                        Op.MemoryAddressSpace == NdMemoryAddressSpace::Default;
      if (!Seed)
        for (unsigned I = 0; I < Op.NumInputs; ++I)
          RecordUse(Op.Inputs[I]);
    }
    for (const auto &Phi : Block.Phis)
      for (const auto &[Pred, Arg] : Phi.Args)
        RecordUse(Arg);
  }
  for (const auto &Call : Func.CallInfos)
    for (const auto &Argument : Call.Args)
      RecordUse(Argument);
  // A validated physical body with an exact register plan can use
  // scratch live-ins outside that plan. For instance, LDG reads the old
  // destination while replacing only its tag. The assembly preserves the
  // entire register; the source prototype need not accept it from C.
  const bool BoundPhysicalBank =
      TheArch == Arch::AArch64 && Func.AArch64SVEContextRestore &&
      Func.ExactRegisterParameters &&
      std::equal(Parameters.begin(), Parameters.end(), Func.Params.begin(),
                 Func.Params.end(), [](const auto &P, const MedVar &V) {
                   return P.Location.Kind ==
                              SourceABICarrierKind::IntegerRegister &&
                          P.Location.RegisterOffset == V.RegOff;
                 });
  if (!BoundPhysicalBank && !Func.Blocks.empty())
    for (const auto &Op : Func.Blocks.front().Ops) {
      if (Op.Opcode != NdOp::COPY)
        break;
      if (Op.NumInputs != 1 || Op.Output != Op.Inputs[0] ||
          Op.Output.Kind != MedVar::Reg ||
          !UsedRegisters.count({Op.Output.Id, Op.Output.SSAVer}))
        continue;
      const auto Register = Op.Output.RegOff;
      if (!sourceInput(Register))
        continue;
      if ((TRI.regToArgIdx(Register) >= 0 ||
           std::find(TRI.FPParamRegs.begin(), TRI.FPParamRegs.end(),
                     Register) != TRI.FPParamRegs.end()) &&
          RegisterParameter(Register) < 0)
        Valid = false;
    }
  if (!Valid) {
    Func.SourceTypeHint.reset();
    return;
  }
  auto Seeds = sourceStackSeeds(Func, TheArch, TRI, Parameters, Observed);
  if (!Seeds) {
    Func.SourceTypeHint.reset();
    return;
  }
  // Parameters are immutable source values. One pure entry slice per width
  // serves every matching use without inserting instructions into each block
  // or changing a sign extension into a whole-carrier operation.
  std::map<std::pair<int, uint16_t>, MedVar> Prefixes;
  for (auto &R : Rewrites) {
    if (!R.PrefixBytes)
      continue;
    const auto Key = std::pair{R.Parameter.Id, R.PrefixBytes};
    auto Found = Prefixes.find(Key);
    if (Found == Prefixes.end()) {
      if (Seeds->MaximumId == std::numeric_limits<int>::max()) {
        Func.SourceTypeHint.reset();
        return;
      }
      MedOp Slice;
      Slice.Opcode = NdOp::SUBBYTES;
      Slice.Addr = Func.Entry;
      Slice.Output.Kind = MedVar::Temp;
      Slice.Output.TheArch = TheArch;
      Slice.Output.Id = ++Seeds->MaximumId;
      Slice.Output.SSAVer = 1;
      Slice.Output.Size = R.PrefixBytes;
      Slice.addInput(R.Parameter);
      Slice.addInput(MedVar::makeConst(0, TRI.PointerSize,
                                       ConstantAddressProvenance::Scalar));
      Found = Prefixes.emplace(Key, Slice.Output).first;
      Seeds->Operations.push_back(std::move(Slice));
    }
    R.Parameter = Found->second;
  }
  for (const auto &Call : Func.CallInfos)
    if (Call.BlockId == Func.Blocks.front().Id && Call.OpIdx >= 0 &&
        static_cast<size_t>(Call.OpIdx) >= Seeds->Position &&
        Seeds->Operations.size() >
            static_cast<size_t>(std::numeric_limits<int>::max() - Call.OpIdx)) {
      Func.SourceTypeHint.reset();
      return;
    }
  std::vector<MedVar> BoundParams;
  std::vector<MedTypedParam> BoundTypes;
  for (size_t I = 0; I < Parameters.size(); ++I) {
    const auto &Declared = Parameters[I];
    MedVar Param;
    Param.Kind = MedVar::Param;
    Param.Id = -1; // An unused argument still occupies its declared position.
    Param.TheArch = TheArch;
    Param.RegOff = Declared.Location.Kind == SourceABICarrierKind::Stack
                       ? kNoParamReg
                       : Declared.Location.RegisterOffset;
    Param.Size = Declared.Type->Size;
    if (Param.RegOff == kNoParamReg)
      Param.Id = static_cast<int>(I);
    else if (!Func.Blocks.empty())
      for (const auto &Op : Func.Blocks.front().Ops) {
        if (Op.Opcode != NdOp::COPY)
          break;
        if (Op.NumInputs == 1 && Op.Output.Kind == MedVar::Reg &&
            Op.Output == Op.Inputs[0] && Op.Output.RegOff == Param.RegOff) {
          Param.Id = Op.Output.Id;
          break;
        }
      }
    BoundParams.push_back(Param);
    BoundTypes.push_back({Declared.Name, Declared.Type});
  }
  // Discover entry seeds before rewriting their input into a parameter.
  // Otherwise COPY X20 = X20 becomes COPY X20 = param and the declaration
  // loses the physical entry identity needed by HighIR.
  for (const auto &R : Rewrites) {
    R.Op->Inputs[R.Input] = R.Parameter;
    if (R.SliceOffset) {
      R.Op->Opcode = NdOp::SUBBYTES;
      R.Op->Inputs[1] = MedVar::makeConst(*R.SliceOffset, 4);
      R.Op->NumInputs = 2;
    }
  }
  Func.Params = std::move(BoundParams);
  Func.TypedParams = std::move(BoundTypes);
  Func.ReturnType = Hint.ReturnType;
  Func.DefinedReturnBytes = 0;
  Func.SourceTypeHint = std::move(Hint);
  Func.SourceParametersBound = true;
  Func.FPReturnViaX87 = false;
  if (!Seeds->Operations.empty()) {
    auto &Entry = Func.Blocks.front().Ops;
    Entry.insert(Entry.begin() + Seeds->Position, Seeds->Operations.begin(),
                 Seeds->Operations.end());
    for (auto &Call : Func.CallInfos)
      if (Call.BlockId == Func.Blocks.front().Id && Call.OpIdx >= 0 &&
          static_cast<size_t>(Call.OpIdx) >= Seeds->Position)
        Call.OpIdx += static_cast<int>(Seeds->Operations.size());
    Func.FrameHeadroom = std::max(Func.FrameHeadroom, Seeds->Headroom);
  }
}

void refreshInferredMedParameters(MedFunc &Func, Arch TheArch) {
  if (Func.SourceTypeHint || Func.SourceParametersBound)
    return;
  const auto &TRI = getTargetRegInfo(TheArch);
  inferParamTypes(Func, TRI, EntryParameterValues(Func, TRI));
}

void propagateForwardedPointerParams(std::vector<MedFunc> &Funcs,
                                     Arch TheArch) {
  propagateForwardedPointerParams(Funcs, TheArch, {});
}

void propagateForwardedPointerParams(std::vector<MedFunc> &Funcs, Arch TheArch,
                                     const std::set<va_t> &FrameLocalLeaves) {
  const auto &TRI = getTargetRegInfo(TheArch);
  std::map<va_t, size_t> ByEntry;
  std::vector<EntryParameterValues> EntryValues;
  EntryValues.reserve(Funcs.size());
  for (size_t I = 0; I < Funcs.size(); ++I) {
    ByEntry.emplace(Funcs[I].Entry, I);
    EntryValues.emplace_back(Funcs[I], TRI, FrameLocalLeaves);
    // Call-ABI recovery may add a parameter after the local type pass. Keep
    // source declarations authoritative, and refresh only inferred signatures.
    if (!Funcs[I].SourceTypeHint)
      inferParamTypes(Funcs[I], TRI, EntryValues[I]);
  }

  std::map<va_t, std::vector<size_t>> DirectCallers;
  for (size_t I = 0; I < Funcs.size(); ++I)
    for (const MedCallInfo &Call : Funcs[I].CallInfos)
      if (!Call.IsIndirect && ByEntry.count(Call.TargetAddr))
        DirectCallers[Call.TargetAddr].push_back(I);

  std::deque<size_t> Work;
  std::vector<bool> Queued(Funcs.size());
  for (size_t I = 0; I < Funcs.size(); ++I)
    for (const MedTypedParam &Param : Funcs[I].TypedParams)
      if (Param.Type && Param.Type->Kind == NdTypeKind::Ptr) {
        Work.push_back(I);
        Queued[I] = true;
        break;
      }

  while (!Work.empty()) {
    const size_t CalleeIndex = Work.front();
    Work.pop_front();
    Queued[CalleeIndex] = false;
    const MedFunc &Callee = Funcs[CalleeIndex];
    for (size_t CallerIndex : DirectCallers[Callee.Entry]) {
      MedFunc &Caller = Funcs[CallerIndex];
      if (Caller.SourceTypeHint ||
          Caller.TypedParams.size() != Caller.Params.size())
        continue;
      bool Changed = false;
      for (const MedCallInfo &Call : Caller.CallInfos) {
        if (Call.IsIndirect || Call.TargetAddr != Callee.Entry)
          continue;
        const size_t Count =
            std::min(Call.Args.size(), Callee.TypedParams.size());
        for (size_t ArgIndex = 0; ArgIndex < Count; ++ArgIndex) {
          const TypeRef &Type = Callee.TypedParams[ArgIndex].Type;
          if (!Type || Type->Kind != NdTypeKind::Ptr)
            continue;
          const MedVar &Arg = Call.Args[ArgIndex];
          const auto ParamIndex = EntryValues[CallerIndex].parameterIndex(Arg);
          if (!ParamIndex)
            continue;
          if (Caller.TypedParams[*ParamIndex].Type &&
              Caller.TypedParams[*ParamIndex].Type->Kind == NdTypeKind::Ptr)
            continue;
          Caller.TypedParams[*ParamIndex].Type = NdType::makePtr();
          Caller.TypedParams[*ParamIndex].Type->Size = TRI.PointerSize;
          Changed = true;
        }
      }
      if (Changed && !Queued[CallerIndex]) {
        Work.push_back(CallerIndex);
        Queued[CallerIndex] = true;
      }
    }
  }
}

} // namespace neverd
