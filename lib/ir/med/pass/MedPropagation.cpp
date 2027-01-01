//===- MedPropagation.cpp - Copy / constant propagation for MedIR ------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// Copy propagation and constant folding on MedIR SSA form.
/// Handles ADRP+ADD patterns on AArch64 (page_base + page_offset).
///
//===----------------------------------------------------------------------===//

#include "../lower/IndexedMemory.h"
#include "AVR/MedAVRDataAddress.h"
#include "MedCarryChains.h"

#include "neverd/ArchSupport.h"
#include "neverd/Limits.h"
#include "neverd/ir/Limits.h"
#include "neverd/ir/TargetRegInfo.h"
#include "neverd/ir/low/BlockRegisterConstant.h"
#include "neverd/ir/med/LowToMed.h"
#include "neverd/ir/med/MIPS/MIPSIntrinsicShapes.h"
#include "neverd/ir/med/MedConstantPropagation.h"
#include "neverd/ir/med/MedPhiRecomposition.h"
#include "neverd/ir/med/MedScalarShapes.h"
#include "neverd/loader/AArch64LinuxKernel.h"
#include "neverd/loader/BinaryImage.h"
#include "neverd/loader/ReadOnlyBytes.h"

#include "llvm/ADT/DenseMap.h"
#include "llvm/ADT/STLExtras.h"
#include "llvm/Support/MathExtras.h"

#include <algorithm>
#include <functional>
#include <optional>
#include <tuple>

namespace neverd {

/// Whether \p Address is what code holds of a Thumb function to call it, its
/// entry with bit 0 set. The halves an address is put together from do not
/// say what stands there.
static bool isThumbFunctionPointer(const BinaryImage &Image, va_t Address,
                                   const ExecutableCodeOwnerIndex *Owners) {
  if (Image.Arch != Arch::ARM || clearThumbBit(Address) == Address)
    return false;
  const auto Mode = Image.instructionModeAt(clearThumbBit(Address));
  return Mode.value_or(Image.Mode) == InstructionMode::Thumb &&
         Image.hasAuthenticatedFunctionEntryAt(Address, Owners);
}

/// Whether \p Address is what the instruction of \p Op reads as the PC, which
/// names no function that happens to begin there.
static bool isOwnPC(const MedOp &Op, Arch A, va_t Address) {
  return A == Arch::ARM && (Address == Op.Addr + 4 || Address == Op.Addr + 8);
}

void LowToMedConverter::propagate(MedFunc &Func) {
  propagateInvariantConstants(Func);
  recomposeSplitPhis(Func, &NextVarId);
  // Key by (Kind, Id, SSAVer): the MedVar Id space is shared across kinds, and
  // a stack Param's Id (its argument index, e.g. arg6) overlaps with the small
  // allocVarId() ids handed to registers/temps.  Ignoring Kind lets a Param
  // input alias an unrelated register def and get rewritten to it (e.g. arg6 ->
  // RSP), corrupting recovered stack arguments.
  using DefKey = std::tuple<int, int, int>;
  auto keyOf = [](const MedVar &V) -> DefKey {
    return {static_cast<int>(V.Kind), V.Id, V.SSAVer};
  };
  // Output identities and operation storage stay unchanged below. Keep one
  // index for both propagation loops; its pointers observe each rewrite's
  // current opcode and inputs, including folds earlier in the same round.
  // Duplicate definitions keep the last operation in traversal order.
  llvm::DenseMap<DefKey, MedOp *> Defs;

  const unsigned PointerSize = getTargetRegInfo(TargetArch).PointerSize;
  // PowerPC and RISC-V clear the lowest bits of a register that they branch
  // to. On other machines these can say which instruction set a function has.
  const unsigned BranchAlign = isPowerPC(TargetArch) || isRISCV(TargetArch)
                                   ? getTargetRegInfo(TargetArch).MinInsnAlign
                                   : 1;
  const bool MIPSWordAddresses =
      Image && Image->isELF() && hasMIPS32BitAddressIn64BitGPR(TargetArch);
  auto HasExactLoaderProvenance = [&](uint64_t Value) {
    // Value-global inventories cannot distinguish an unrelated numeric/null
    // zero from a different relocation occurrence that legitimately targets
    // VA zero. Exact DataAddress/CodeAddress occurrences are handled by the
    // provenance branch in Describe below.
    return Value != 0 && Image &&
           (Image->RelocDataAddrs.count(Value) != 0 ||
            Image->WritableRelocDataAddrs.count(Value) != 0 ||
            Image->RodataAnchorSeg.count(Value) != 0 ||
            Image->CodeRefTargets.count(Value) != 0);
  };
  auto MayConstantRelocate = [&](uint64_t Value, uint16_t Size) {
    const bool IsPointerWidth =
        Size == 0 || PointerSize == 0 || Size >= PointerSize;
    if (!Image)
      return false;
    if (HasExactLoaderProvenance(Value))
      return true;
    if (!IsPointerWidth)
      return false;
    const bool Potential = Image->isPotentiallyRelocatableAddress(Value);
    const bool Eligible = Value > limits::kMinGlobalDataAddr ||
                          Image->hasObjectDataProvenance(Value) ||
                          Image->WritableRelocDataAddrs.count(Value) != 0 ||
                          Image->CodeRefTargets.count(Value) != 0 ||
                          (!Image->getSegmentFor(Value) && Potential);
    return Eligible && Potential;
  };

  for (auto &Blk : Func.Blocks) {
    for (auto &Op : Blk.Ops) {
      if (Op.Output.Id >= 0 && Op.Output.Size > 0 &&
          !isRuntimeConstant(Blk, Op))
        Defs[keyOf(Op.Output)] = &Op;
    }
  }

  const auto Plain = [](const MedOp &Op) {
    return Op.Output.Size && !Op.Dead &&
           Op.RegistrationRoot == MedOp::RegistrationRootKind::None &&
           !Op.SourceCallHint && Op.IntrinsicOutputs.empty() &&
           Op.MemoryOrdering == NdMemoryOrdering::None &&
           Op.MemoryAddressSpace == NdMemoryAddressSpace::Default;
  };
  // Complement and modular negation are distinct involutions at one unchanged
  // bit width. Look through named SSA producers, never through a truncate or
  // a new register definition. Producers and observed flag calculations stay
  // for the normal DCE owner.
  const auto PlainInvolution = [&](const MedOp &Op) {
    return (Op.Opcode == NdOp::INT_NOT || Op.Opcode == NdOp::INT_NEGATE ||
            Op.Opcode == NdOp::INT_NEG2) &&
           Op.NumInputs == 1 && Op.Inputs[0].Size == Op.Output.Size &&
           Plain(Op);
  };
  const auto PlainProjection = [&](const MedOp &Op) {
    return (Op.Opcode == NdOp::SUBBYTES || Op.Opcode == NdOp::CONCAT) &&
           medScalarByteProjectionIsValid(Op) && Plain(Op);
  };

  // Copy propagation: if def is COPY from another var, replace uses
  bool Changed = true;
  int Iters = 0;
  while (Changed &&
         Iters++ < ::neverd::limits::ir::kMaxMedCopyPropagationRounds) {
    Changed = false;
    for (auto &Blk : Func.Blocks) {
      for (auto &Op : Blk.Ops) {
        for (uint8_t I = 0; I < Op.NumInputs; ++I) {
          auto It = Defs.find(keyOf(Op.Inputs[I]));
          if (It == Defs.end())
            continue;

          const auto *Def = It->second;
          // A COPY may also be an explicit register-view conversion (for
          // example, the scalar 4-byte view of a 16-byte vector register).
          // Replacing such a use with a differently sized source erases that
          // conversion boundary and can make SUBBYTES or integer extensions
          // structurally invalid.
          if (Def->Opcode == NdOp::COPY && Def->NumInputs == 1 &&
              Def->RegistrationRoot == MedOp::RegistrationRootKind::None &&
              Def->Inputs[0].Size == Op.Inputs[I].Size) {
            MedVar Replacement = Def->Inputs[0];
            if (Replacement.isConst() &&
                !canPropagateConstantToOperand(Op.Opcode, I))
              continue;
            // COPY is value transport, so an untagged immediate remains
            // role-neutral at its definition.  Once SSA substitutes it into a
            // numeric operand, classify only this occurrence as scalar.  Exact
            // loader/decoder provenance is never overwritten, and other COPY,
            // SELECT, memory, or control uses of the same definition remain
            // pointer-capable.
            if (Replacement.isConst() &&
                Replacement.Provenance == ConstantAddressProvenance::Unknown &&
                isNumericConstantOperand(Op.Opcode, I))
              Replacement.Provenance = ConstantAddressProvenance::Scalar;
            if (Op.Inputs[I] != Replacement) {
              Op.Inputs[I] = Replacement;
              Changed = true;
            }
          }
        }
        if (Op.Opcode == NdOp::SUBBYTES && PlainProjection(Op)) {
          const auto At = Defs.find(keyOf(Op.Inputs[0]));
          if (At != Defs.end() && At->second->Opcode == NdOp::CONCAT &&
              PlainProjection(*At->second) &&
              At->second->Output.Size == Op.Inputs[0].Size) {
            const auto &Join = *At->second;
            uint64_t Offset = Op.Inputs[1].ConstVal;
            const MedVar *Part = nullptr;
            if (Offset >= Join.Inputs[1].Size) {
              Offset -= Join.Inputs[1].Size;
              Part = &Join.Inputs[0];
            } else if (Op.Output.Size <= Join.Inputs[1].Size - Offset) {
              Part = &Join.Inputs[1];
            }
            if (Part) {
              Op.Inputs[0] = *Part;
              if (!Offset && Part->Size == Op.Output.Size) {
                Op.Opcode = NdOp::COPY;
                Op.NumInputs = 1;
              } else {
                Op.Inputs[1] = MedVar::makeConst(Offset, Op.Inputs[1].Size);
              }
              Changed = true;
            }
          }
        }
        // A chain of narrow additions, subtractions, comparisons or shifts
        // that carry from piece to piece, over the halves of wide values.
        const auto DefOf = [&](const MedVar &V) -> const MedOp * {
          const auto At = Defs.find(keyOf(V));
          return At == Defs.end() ? nullptr : At->second;
        };
        // The AVR does a pair's and a wider value's arithmetic a byte at a
        // time; other targets' passes read their own pieces.
        if (isAVR(TargetArch) && foldCarryChain(Op, DefOf))
          Changed = true;
        // An AVR data address taken from the stack pointer.
        if (isAVR(TargetArch) && foldAVRStackAddress(Op, DefOf))
          Changed = true;
        if (mipsScalarMedShapeIsValid(Op, TargetArch) &&
            static_cast<Intrinsic>(Op.Inputs[0].ConstVal) ==
                Intrinsic::MIPSAccumulatorAfterWrite &&
            Op.Inputs[1].isConst()) {
          if (!Op.Inputs[1].ConstVal) {
            Op.Opcode = NdOp::COPY;
            Op.Inputs[0] = Op.Inputs[2];
            Op.NumInputs = 1;
          } else {
            Op.Inputs[0] = MedVar::makeConst(
                uint64_t(Intrinsic::MIPSUnpredictable), sizeof(Intrinsic));
            Op.NumInputs = 1;
          }
          Changed = true;
        }
        if (mipsScalarMedShapeIsValid(Op, TargetArch) &&
            static_cast<Intrinsic>(Op.Inputs[0].ConstVal) ==
                Intrinsic::MIPSLwrUpper) {
          const auto &Address = Op.Inputs[1];
          const auto &Old = Op.Inputs[2];
          const auto StableScalar = [&](const MedVar &V) {
            return V.isConst() &&
                   (V.Provenance == ConstantAddressProvenance::Scalar ||
                    (V.Provenance == ConstantAddressProvenance::Unknown &&
                     !HasExactLoaderProvenance(V.ConstVal) &&
                     !MayConstantRelocate(V.ConstVal, V.Size)));
          };
          bool Defined =
              StableScalar(Address) &&
              mips::mergeAccess(*mips::mergeLoad(Intrinsic::MIPSLwr),
                                Address.ConstVal, archLittleEndian(TargetArch))
                      .Count == 4;
          Defined |= StableScalar(Old) &&
                     Old.ConstVal == mips::signExtendWord(Old.ConstVal);
          const auto At = Defs.find(keyOf(Old));
          if (At != Defs.end()) {
            const auto &Definition = *At->second;
            Defined |= Definition.Opcode == NdOp::INT_SEXT &&
                       Definition.NumInputs == 1 &&
                       Definition.Output.Size == 8 &&
                       Definition.Inputs[0].Size == 4 && !Definition.Dead;
          }
          if (Defined) {
            Op.Opcode = NdOp::INT_ASHR;
            Op.Inputs[0] = Op.Inputs[3];
            Op.Inputs[1] = MedVar::makeConst(31, 4);
            Op.NumInputs = 2;
            Changed = true;
          }
        }
        if (PlainInvolution(Op)) {
          const auto At = Defs.find(keyOf(Op.Inputs[0]));
          if (At != Defs.end() && PlainInvolution(*At->second) &&
              At->second->Output.Size == Op.Output.Size &&
              (At->second->Opcode == NdOp::INT_NEG2) ==
                  (Op.Opcode == NdOp::INT_NEG2)) {
            const auto Value = At->second->Inputs[0];
            Op.Opcode = NdOp::COPY;
            Op.Inputs[0] = Value;
            Changed = true;
          }
        }
      }
    }
  }

  // Absorption only compares already named SSA values. It neither expands
  // their definitions nor evaluates their producers, so a large dispatcher
  // expression costs the same as a register operand. Keep loads, calls and
  // their effects as separate operations for the ordinary DCE policy.
  auto FoldWordAbsorption = [&](MedOp &Op) {
    const auto PlainWord = [](const MedOp &Value) {
      return (Value.Opcode == NdOp::INT_AND || Value.Opcode == NdOp::INT_OR) &&
             Value.NumInputs == 2 && Value.Output.Size &&
             Value.Output.Size <= sizeof(uint64_t) &&
             Value.Inputs[0].Size == Value.Output.Size &&
             Value.Inputs[1].Size == Value.Output.Size && !Value.Dead &&
             Value.RegistrationRoot == MedOp::RegistrationRootKind::None &&
             !Value.SourceCallHint && Value.IntrinsicOutputs.empty() &&
             Value.MemoryOrdering == NdMemoryOrdering::None &&
             Value.MemoryAddressSpace == NdMemoryAddressSpace::Default;
    };
    if (!PlainWord(Op))
      return false;
    for (unsigned I = 0; I < 2; ++I) {
      const auto &Retained = Op.Inputs[1 - I];
      // Two Unspecified occurrences do not denote one stable machine word.
      if (!Retained.isConst() &&
          (Retained.Id < 0 ||
           (Retained.Kind != MedVar::Reg && Retained.Kind != MedVar::Temp &&
            Retained.Kind != MedVar::Param)))
        continue;
      const auto It = Defs.find(keyOf(Op.Inputs[I]));
      if (It == Defs.end())
        continue;
      const auto &Nested = *It->second;
      if (!PlainWord(Nested) || Nested.Opcode == Op.Opcode ||
          Nested.Output.Size != Op.Output.Size ||
          (Nested.Inputs[0] != Retained && Nested.Inputs[1] != Retained))
        continue;
      // x | (x & y) and x & (x | y) retain x's width and address provenance.
      const auto Value = Retained;
      Op.Opcode = NdOp::COPY;
      Op.Inputs[0] = Value;
      Op.NumInputs = 1;
      return true;
    }
    return false;
  };

  // The most \p V can be as an unsigned number, where its definitions say:
  // a constant, a mask, a value widened from fewer bytes, and sums, products
  // and shifts of such. \p Work is the definitions it may still read.
  std::function<std::optional<uint64_t>(const MedVar &, unsigned &)>
      upperBound =
          [&](const MedVar &V, unsigned &Work) -> std::optional<uint64_t> {
    if (V.isConst())
      return isAddressProvenance(V.Provenance)
                 ? std::nullopt
                 : std::optional<uint64_t>(V.ConstVal);
    const std::optional<uint64_t> Width =
        V.Size && V.Size < sizeof(uint64_t)
            ? std::optional<uint64_t>((uint64_t{1} << (V.Size * 8)) - 1)
            : std::nullopt;
    const auto Def = Defs.find(keyOf(V));
    if (Def == Defs.end() || !Work)
      return Width;
    --Work;
    const MedOp &Op = *Def->second;
    const auto Narrower = [&](std::optional<uint64_t> Bound) {
      return Bound && (!Width || *Bound < *Width) ? Bound : Width;
    };
    switch (Op.Opcode) {
    case NdOp::COPY:
    case NdOp::INT_ZEXT:
      return Op.NumInputs == 1 ? Narrower(upperBound(Op.Inputs[0], Work))
                               : Width;
    case NdOp::INT_SEXT: {
      // A value whose sign bit is clear widens to itself.
      if (Op.NumInputs != 1 || !Op.Inputs[0].Size ||
          Op.Inputs[0].Size >= sizeof(uint64_t))
        return Width;
      const auto From = upperBound(Op.Inputs[0], Work);
      return From && *From < (uint64_t{1} << (Op.Inputs[0].Size * 8 - 1))
                 ? Narrower(From)
                 : Width;
    }
    case NdOp::SUBBYTES:
      // The low bytes of a value are no more than the value.
      return Op.NumInputs == 2 && Op.Inputs[1].isConst() &&
                     Op.Inputs[1].ConstVal == 0
                 ? Narrower(upperBound(Op.Inputs[0], Work))
                 : Width;
    case NdOp::INT_AND: {
      if (Op.NumInputs != 2)
        return Width;
      const auto Left = upperBound(Op.Inputs[0], Work);
      const auto Right = upperBound(Op.Inputs[1], Work);
      if (Left && Right)
        return Narrower(std::min(*Left, *Right));
      return Narrower(Left ? Left : Right);
    }
    case NdOp::INT_ADD:
    case NdOp::INT_MULT: {
      if (Op.NumInputs != 2)
        return Width;
      const auto Left = upperBound(Op.Inputs[0], Work);
      const auto Right = upperBound(Op.Inputs[1], Work);
      if (!Left || !Right)
        return Width;
      bool Overflowed = false;
      const uint64_t Most =
          Op.Opcode == NdOp::INT_ADD
              ? llvm::SaturatingAdd(*Left, *Right, &Overflowed)
              : llvm::SaturatingMultiply(*Left, *Right, &Overflowed);
      if (Overflowed)
        return Width;
      return Narrower(Most);
    }
    case NdOp::INT_RIGHT: {
      if (Op.NumInputs != 2 || !Op.Inputs[1].isConst() ||
          isAddressProvenance(Op.Inputs[1].Provenance) ||
          Op.Inputs[1].ConstVal >= 64)
        return Width;
      const auto From = upperBound(Op.Inputs[0], Work);
      return Narrower(
          From ? std::optional<uint64_t>(*From >> Op.Inputs[1].ConstVal)
               : std::nullopt);
    }
    default:
      return Width;
    }
  };
  // Whether a constant is the base of the image, as its loader places it.
  const auto IsImageBase = [&](const MedVar &C) {
    return C.isConst() && isExactAddressProvenance(C.Provenance) &&
           (C.Size == 0 || PointerSize == 0 || C.Size >= PointerSize) &&
           C.ConstVal == Image->Base;
  };
  // A PE exception handler can restore the page from ADRP and meet an
  // ordinary path holding that same page. The page by itself is incomplete.
  const auto IsPage = [&](const MedVar &C) {
    return TargetArch == Arch::AArch64 && Image->Arch == TargetArch &&
           Image->isCOFF() && Image->is64Bit() && !Image->IsRelocatable &&
           C.isConst() && C.Size == PointerSize &&
           C.Provenance == ConstantAddressProvenance::AddressFragment &&
           C.ConstVal % kPageSize4K == 0;
  };
  const auto IsBase = [&](const MedVar &C) {
    return IsImageBase(C) || IsPage(C);
  };
  // Only ask about bases the function can hold.
  bool BaseInHand = false;
  if (Image && Image->PEHeaderBytes)
    for (const auto &Blk : Func.Blocks) {
      for (const PhiNode &Phi : Blk.Phis)
        for (const auto &Arm : Phi.Args)
          BaseInHand |= IsBase(Arm.second);
      for (const auto &Op : Blk.Ops)
        for (uint8_t I = 0; I < Op.NumInputs; ++I)
          BaseInHand |= IsBase(Op.Inputs[I]);
    }
  // The values that hold it on every path, each with the constant it holds:
  // the invariant constants of the function as one round of the folds below
  // finds it. A fold makes the constant an instruction forms, so the solver
  // that ran before them has not seen it, and a join that carries it around
  // a loop is no copy of it.
  llvm::DenseMap<DefKey, MedVar> BaseHolders;
  int BaseRound = -1;
  const auto baseHeldBy = [&](const MedVar &V) -> const MedVar * {
    if (!BaseInHand || V.isConst() || V.Size != PointerSize)
      return nullptr;
    if (BaseRound != Iters) {
      BaseRound = Iters;
      BaseHolders.clear();
      forEachInvariantConstant(
          Func, [&](const MedVar &Value, const MedVar &Constant) {
            if (Value.Size == PointerSize && IsBase(Constant))
              BaseHolders.try_emplace(keyOf(Value), Constant);
          });
    }
    const auto Held = BaseHolders.find(keyOf(V));
    return Held == BaseHolders.end() ? nullptr : &Held->second;
  };
  const auto holdsImageBase = [&](const MedVar &V) {
    const auto *Held = baseHeldBy(V);
    return Held && IsImageBase(*Held);
  };
  // Whether \p Address lies in a table one of the function's own dispatches
  // reads. The switch stands for those reads, and names them as they are.
  const auto inDispatchTable = [&](uint64_t Address, uint64_t Width = 1) {
    return llvm::any_of(Func.JumpTables, [&](const JumpTable &Table) {
      return llvm::any_of(
          Table.StorageRanges, [&](const JumpTableStorageRange &Range) {
            const uint64_t Stride =
                Range.EntryStride ? Range.EntryStride : Range.EntrySize;
            bool Overflowed = false;
            const uint64_t Bytes = llvm::SaturatingMultiply(
                Stride, Range.PhysicalSlotCount, &Overflowed);
            if (Address < Range.BaseAddr)
              return (Overflowed || Bytes) && Range.BaseAddr - Address < Width;
            return Overflowed || Address - Range.BaseAddr < Bytes;
          });
    });
  };
  // A PE32+ data address can take its distance from a read-only DWORD.
  // Prove just that operand of the addition. Other uses of the load still
  // observe the original number, and the load itself remains for DCE.
  const auto imageDefinition = [&](const MedVar &V, NdOp Code,
                                   unsigned Count) -> const MedOp * {
    if (V.isConst() || V.Id < 0)
      return nullptr;
    const auto It = Defs.find(keyOf(V));
    if (It == Defs.end())
      return nullptr;
    const auto &Def = *It->second;
    if (Def.Opcode != Code || Def.NumInputs != Count ||
        Def.Output.Size != V.Size || !Plain(Def) || Def.SourceObserved ||
        Def.ReturnAddressRead || Def.SourceReturnSlotOffset)
      return nullptr;
    return &Def;
  };
  const auto imageDistanceSlot = [&](const MedVar &V) -> const MedVar * {
    const auto *Extend = imageDefinition(V, NdOp::INT_ZEXT, 1);
    if (!Extend || Extend->Inputs[0].Size != sizeof(uint32_t))
      return nullptr;
    const auto *Load = imageDefinition(Extend->Inputs[0], NdOp::LOAD, 1);
    return Load && Load->Inputs[0].Size == PointerSize ? &Load->Inputs[0]
                                                       : nullptr;
  };
  const auto imageDistance =
      [&](const MedVar &Location) -> std::optional<uint32_t> {
    // A PC-relative address can become a constant after the copy pass.
    // Look through that definition with its original address provenance.
    const auto *Copy = imageDefinition(Location, NdOp::COPY, 1);
    const auto &Slot = Copy ? Copy->Inputs[0] : Location;
    if (!Slot.isConst() || Slot.Size != PointerSize ||
        Location.Size != PointerSize ||
        !isExactAddressProvenance(Slot.Provenance) ||
        isCodeAddressProvenance(Slot.Provenance) ||
        Slot.AddressOwnerVA != InvalidVA ||
        inDispatchTable(Slot.ConstVal, sizeof(uint32_t)))
      return std::nullopt;
    auto RVA = readImmutablePEDataRVA(*Image, Slot.ConstVal);
    if (!RVA || inDispatchTable(Image->Base + *RVA))
      return std::nullopt;
    return RVA;
  };
  // Whether an operation other than \p Reader observes \p V. A temporary
  // that copies it and that nothing reads observes nothing. A register that
  // copies it may be read by code the operations do not show, a call's
  // argument or a value the function leaves behind.
  const auto readBeside = [&](const MedVar &V, const MedOp &Reader) {
    const auto Read = [&](const MedVar &Of, const MedOp *Except, auto &&Then) {
      for (const auto &Blk : Func.Blocks) {
        for (const PhiNode &Phi : Blk.Phis) {
          if (Phi.ExceptionalEntry && keyOf(*Phi.ExceptionalEntry) == keyOf(Of))
            return true;
          for (const auto &Arm : Phi.Args)
            if (keyOf(Arm.second) == keyOf(Of))
              return true;
        }
        for (const auto &Op : Blk.Ops)
          if (&Op != Except)
            for (uint8_t I = 0; I < Op.NumInputs; ++I)
              if (keyOf(Op.Inputs[I]) == keyOf(Of) && Then(Op))
                return true;
      }
      return false;
    };
    return Read(V, &Reader, [&](const MedOp &Other) {
      return Other.Opcode != NdOp::COPY || Other.NumInputs != 1 ||
             Other.Output.Kind != MedVar::Temp ||
             Read(Other.Output, nullptr, [](const MedOp &) { return true; });
    });
  };
  // Whether \p V counts elements of a table rather than names a place in
  // the image: a product with a constant of two or more or a shift left by a
  // constant, also widened or copied, or a value that stays below \p Limit.
  const auto countsElements = [&](MedVar V, uint64_t Limit) {
    unsigned Work = ::neverd::limits::ir::kMaxMedTableIndexBoundWork;
    if (const auto Most = upperBound(V, Work); Most && *Most < Limit)
      return true;
    const auto Constant = [&](const MedVar &C) -> std::optional<uint64_t> {
      if (C.isConst() && !isAddressProvenance(C.Provenance))
        return C.ConstVal;
      return std::nullopt;
    };
    for (unsigned Depth = 0;
         Depth < ::neverd::limits::ir::kMaxMedTableIndexScaleDepth; ++Depth) {
      const auto Def = Defs.find(keyOf(V));
      if (Def == Defs.end())
        return false;
      const MedOp &Op = *Def->second;
      switch (Op.Opcode) {
      case NdOp::COPY:
      case NdOp::INT_ZEXT:
      case NdOp::INT_SEXT:
        if (Op.NumInputs != 1 || Op.Inputs[0].isConst())
          return false;
        V = Op.Inputs[0];
        continue;
      case NdOp::SUBBYTES:
        if (Op.NumInputs != 2 || Op.Inputs[0].isConst() ||
            !Op.Inputs[1].isConst() || Op.Inputs[1].ConstVal != 0)
          return false;
        V = Op.Inputs[0];
        continue;
      case NdOp::INT_MULT:
        if (Op.NumInputs != 2)
          return false;
        for (unsigned I = 0; I < 2; ++I)
          if (const auto Factor = Constant(Op.Inputs[I]))
            return *Factor >= 2;
        return false;
      case NdOp::INT_LEFT:
        if (Op.NumInputs != 2)
          return false;
        if (const auto Shift = Constant(Op.Inputs[1]))
          return *Shift >= 1 && *Shift < 64;
        return false;
      default:
        return false;
      }
    }
    return false;
  };

  // Constant folding: fold binary ops of two constants
  Changed = true;
  Iters = 0;
  while (Changed &&
         Iters++ < ::neverd::limits::ir::kMaxMedFoldPropagationRounds) {
    Changed = false;
    for (auto &Blk : Func.Blocks) {
      for (auto &Op : Blk.Ops) {
        // n32 and wide o32 carry ELF32 addresses sign-extended in GPRs.
        // Memory uses the relocated word. Integer users still observe all
        // eight register bytes, and a loaded pointer still reads its cell.
        if (MIPSWordAddresses &&
            ((Op.Opcode == NdOp::LOAD && Op.NumInputs == 1) ||
             (Op.Opcode == NdOp::STORE && Op.NumInputs == 2)) &&
            Op.MemoryAddressSpace == NdMemoryAddressSpace::Default &&
            Op.Inputs[0].Size == 8 && !Op.Inputs[0].isConst()) {
          auto It = Defs.find(keyOf(Op.Inputs[0]));
          if (It != Defs.end()) {
            const MedOp &Def = *It->second;
            if (Def.Opcode == NdOp::INT_SEXT && Def.NumInputs == 1 &&
                Def.Output.Size == 8 && Def.Inputs[0].Size == PointerSize &&
                Def.Inputs[0].isConst() &&
                isExactAddressProvenance(Def.Inputs[0].Provenance)) {
              Op.Inputs[0] = Def.Inputs[0];
              Changed = true;
            }
          }
        }
        const bool Extends = Op.Opcode == NdOp::INT_SEXT && Op.NumInputs == 1;
        if (Op.NumInputs < 2 && !Extends)
          continue;
        // Some lifters emit the boolean flag directly, without passing
        // through MedFlags' compound-condition rewrite. Both routes use the
        // same identity rule; producers and their effects remain separate.
        if (Op.NumInputs == 2 && Op.Output.Size == 1 && !Op.Dead &&
            Op.RegistrationRoot == MedOp::RegistrationRootKind::None &&
            !Op.SourceCallHint && Op.IntrinsicOutputs.empty() &&
            Op.MemoryOrdering == NdMemoryOrdering::None &&
            Op.MemoryAddressSpace == NdMemoryAddressSpace::Default) {
          if (const auto Known = selfComparisonConstant(Op.Opcode, Op.Inputs[0],
                                                        Op.Inputs[1])) {
            Op.Opcode = NdOp::COPY;
            Op.Inputs[0] = MedVar::makeConst(*Known, 1);
            Op.NumInputs = 1;
            Changed = true;
            continue;
          }
        }
        if (FoldWordAbsorption(Op)) {
          Changed = true;
          continue;
        }
        switch (Op.Opcode) {
        case NdOp::INT_ADD:
        case NdOp::INT_SUB:
        case NdOp::INT_AND:
        case NdOp::INT_OR:
        case NdOp::INT_XOR:
        case NdOp::INT_MULT:
        case NdOp::INT_LEFT:
        case NdOp::INT_RIGHT:
        case NdOp::INT_ASHR:
        case NdOp::INT_EQUAL:
        case NdOp::INT_NOTEQUAL:
        case NdOp::INT_LESS:
        case NdOp::INT_SLESS:
        case NdOp::INT_LESSEQUAL:
        case NdOp::INT_SLESSEQUAL:
        case NdOp::SELECT:
        case NdOp::INT_SEXT:
        case NdOp::SUBBYTES:
          break;
        default:
          continue;
        }

        struct ConstantInfo {
          uint64_t Value = 0;
          bool MayRelocate = false;
          bool HasAddressOrigin = false;
          bool HasAddressFragment = false;
          bool IsStableScalar = false;
          ConstantAddressProvenance Provenance =
              ConstantAddressProvenance::Unknown;
          uint64_t AddressOwnerVA = InvalidVA;
        };
        auto Describe = [&](const MedVar &C) {
          const bool FullWidth =
              (C.Size == 0 || PointerSize == 0 || C.Size >= PointerSize);
          const bool ExactOrigin =
              isExactAddressProvenance(C.Provenance) && FullWidth;
          const bool Fragment =
              C.Provenance == ConstantAddressProvenance::AddressFragment &&
              FullWidth;
          // A narrow address marker cannot be materialized, but its bit
          // pattern is still relocation-dependent.  Keep it out of ordinary
          // constant folding so a later widen cannot resurrect a frozen VA.
          bool MayRelocate = isAddressProvenance(C.Provenance);
          if (C.Provenance == ConstantAddressProvenance::Unknown)
            MayRelocate = HasExactLoaderProvenance(C.ConstVal) ||
                          MayConstantRelocate(C.ConstVal, C.Size);
          const bool StableScalar =
              C.Provenance == ConstantAddressProvenance::Scalar ||
              (C.Provenance == ConstantAddressProvenance::Unknown &&
               !MayRelocate);
          return ConstantInfo{C.ConstVal,      MayRelocate,  ExactOrigin,
                              Fragment,        StableScalar, C.Provenance,
                              C.AddressOwnerVA};
        };
        const auto Literal = [&](const MedVar &V) -> const MedVar * {
          if (V.isConst())
            return &V;
          auto It = Defs.find(keyOf(V));
          if (It != Defs.end() && It->second->Opcode == NdOp::COPY &&
              It->second->NumInputs == 1 && It->second->Inputs[0].isConst() &&
              It->second->Output.Size == V.Size &&
              It->second->Inputs[0].Size == V.Size)
            return &It->second->Inputs[0];
          return nullptr;
        };

        // A word computed here, after invariant propagation, may be widened
        // by its sign and read back in parts. SUBBYTES transports bits and
        // does not by itself establish that an untagged word is a number.
        if (Op.Opcode == NdOp::INT_SEXT || Op.Opcode == NdOp::SUBBYTES) {
          const auto *Input = Literal(Op.Inputs[0]);
          if (!Input)
            continue;
          const bool Numeric =
              Extends ? Describe(*Input).IsStableScalar
                      : Input->Provenance == ConstantAddressProvenance::Scalar;
          if (!Numeric)
            continue;
          if (auto Value = medConstantView(Op, *Input)) {
            Value->Provenance = ConstantAddressProvenance::Scalar;
            Op.Opcode = NdOp::COPY;
            Op.Inputs[0] = *Value;
            Op.NumInputs = 1;
            Changed = true;
          }
          continue;
        }
        const auto ResolveConst =
            [&](const MedVar &V) -> std::optional<ConstantInfo> {
          if (const auto *Input = Literal(V))
            return Describe(*Input);
          return std::nullopt;
        };
        auto A = ResolveConst(Op.Inputs[0]);
        if (Op.Opcode == NdOp::SELECT) {
          // A scalar constant chooses one SSA value. Preserve the chosen
          // value's identity and relocation provenance, without evaluating
          // or retaining dependencies on the unselected register.
          if (Op.NumInputs != 3 || !A || !A->IsStableScalar ||
              Op.RegistrationRoot != MedOp::RegistrationRootKind::None ||
              Op.SourceCallHint || !Op.IntrinsicOutputs.empty() ||
              Op.MemoryOrdering != NdMemoryOrdering::None ||
              Op.MemoryAddressSpace != NdMemoryAddressSpace::Default ||
              !Op.Inputs[0].Size || Op.Inputs[0].Size > 8)
            continue;
          const unsigned Bits = Op.Inputs[0].Size * 8;
          const uint64_t Condition =
              Bits == 64 ? A->Value : A->Value & ((uint64_t{1} << Bits) - 1);
          const auto Selected = Op.Inputs[Condition ? 1 : 2];
          if (!Op.Output.Size || Selected.Size != Op.Output.Size)
            continue;
          Op.Opcode = NdOp::COPY;
          Op.Inputs[0] = Selected;
          Op.NumInputs = 1;
          Changed = true;
          continue;
        }
        auto B = ResolveConst(Op.Inputs[1]);
        // Complete a page only at the adjustment to a mapped data address.
        // Neither a separate use of the page nor the image-relative table
        // logic below may treat the fragment as an image base.
        if (Op.Opcode == NdOp::INT_ADD && Op.NumInputs == 2 &&
            A.has_value() != B.has_value() && (A ? A : B)->IsStableScalar)
          if (const MedVar *Held = baseHeldBy(Op.Inputs[A ? 1 : 0])) {
            const auto Offset = (A ? A : B)->Value;
            const auto Address = Held->ConstVal + Offset;
            const auto *Data = IsPage(*Held) && Offset < kPageSize4K &&
                                       Op.Output.Size == PointerSize
                                   ? Image->getSegmentFor(Address)
                                   : nullptr;
            if ((IsImageBase(*Held) ||
                 (Data && Data->isReadable() && !Data->isExecutable())) &&
                !inDispatchTable(Address))
              (A ? B : A) = Describe(*Held);
          }
        // An absorbing scalar mask observes none of the other operand's bits.
        // Keep that operand's producer and memory effects for ordinary DCE;
        // only this pure value operation becomes a constant. An address
        // whose original VA is zero is not a scalar zero after relocation.
        if ((Op.Opcode == NdOp::INT_AND || Op.Opcode == NdOp::INT_OR) &&
            Op.NumInputs == 2 && Op.Output.Size &&
            Op.Output.Size <= sizeof(uint64_t) &&
            Op.Inputs[0].Size == Op.Output.Size &&
            Op.Inputs[1].Size == Op.Output.Size && !Op.Dead &&
            Op.RegistrationRoot == MedOp::RegistrationRootKind::None &&
            !Op.SourceCallHint && Op.IntrinsicOutputs.empty() &&
            Op.MemoryOrdering == NdMemoryOrdering::None &&
            Op.MemoryAddressSpace == NdMemoryAddressSpace::Default) {
          std::optional<uint64_t> Absorbed;
          for (const auto *Value : {&A, &B})
            if (*Value && (*Value)->IsStableScalar)
              if (auto Bits = absorbingBitwiseConstant(
                      Op.Opcode, Op.Output.Size, (*Value)->Value))
                Absorbed = Bits;
          if (Absorbed) {
            Op.Opcode = NdOp::COPY;
            Op.Inputs[0] = MedVar::makeConst(*Absorbed, Op.Output.Size,
                                             ConstantAddressProvenance::Scalar);
            Op.NumInputs = 1;
            Changed = true;
            continue;
          }
        }
        // An image-relative table. MSVC keeps the base of the image in a
        // register and reaches a table at its distance from it, as
        // `[base + index * scale + distance]`, or forms `index * scale +
        // distance` first and adds the base. The base and the distance
        // together are the table's address, which a rebuilt image places
        // anew; the distance alone is a number of the original image. Of the
        // two other terms only one can be that distance: a term scaled by
        // its element size, or one too small to leave the headers, counts
        // elements. So does the index of an operand whose base register
        // holds the image's base and whose displacement leaves the headers:
        // the instruction itself addresses the image at that distance. Form
        // the address as one constant the loader relocates and add the index
        // to it.
        if (Op.Opcode == NdOp::INT_ADD && Op.NumInputs == 2 && Image &&
            Image->PEHeaderBytes && PointerSize &&
            Op.Output.Size == PointerSize && !Op.Dead &&
            Op.RegistrationRoot == MedOp::RegistrationRootKind::None &&
            !Op.SourceCallHint && Op.IntrinsicOutputs.empty()) {
          bool Formed = false;
          // Either operand may be the sum of the other two terms.
          for (unsigned Inside = 0; Inside < 2 && !Formed; ++Inside) {
            const auto Inner = Defs.find(keyOf(Op.Inputs[Inside]));
            if (Op.Inputs[Inside].isConst() || Inner == Defs.end() ||
                Inner->second->Opcode != NdOp::INT_ADD ||
                Inner->second->NumInputs != 2 ||
                Inner->second->Output.Size != PointerSize)
              continue;
            const MedOp &Sum = *Inner->second;
            // The term outside the sum, then the two inside it.
            const MedVar Terms[3] = {Op.Inputs[1 - Inside], Sum.Inputs[0],
                                     Sum.Inputs[1]};
            // One term is the distance, a number of the image as it was
            // linked. No other is a number, but the base may be written out.
            int Base = -1, Distance = -1;
            uint64_t Table = 0;
            bool Plain = true;
            for (int T = 0; T < 3 && Plain; ++T) {
              const auto Number = ResolveConst(Terms[T]);
              if (!Number)
                continue;
              if (Number->HasAddressOrigin && Number->Value == Image->Base &&
                  Base < 0) {
                Base = T;
              } else if (Number->IsStableScalar && Distance < 0) {
                Distance = T;
                Table = Image->Base + Number->Value;
              } else {
                Plain = false;
              }
            }
            const Segment *Holder = Plain && Distance >= 0 &&
                                            Table >= Image->Base &&
                                            !Image->imageBaseOffset(Table)
                                        ? Image->getSegmentFor(Table)
                                        : nullptr;
            // In a section of code the place may be code, or a table no
            // object names, and neither C view has an object to form there.
            if (!Holder || Holder->isExecutable() || inDispatchTable(Table))
              continue;
            // Whether the instruction or the other term says the distance is
            // the one this term is added to, if it holds the base. An operand
            // has its base register inside the sum and its displacement
            // outside.
            const auto Addresses = [&](int Held) {
              return (Held != 0 && Distance == 0 && Sum.Addr == Op.Addr &&
                      Op.Addr != InvalidVA) ||
                     countsElements(Terms[3 - Held - Distance],
                                    Image->PEHeaderBytes);
            };
            if (Base >= 0) {
              if (!Addresses(Base))
                continue;
            } else {
              // A register may hold the base through copies and joins.
              for (int T = 0; T < 3; ++T) {
                if (T == Distance || !Addresses(T) || !holdsImageBase(Terms[T]))
                  continue;
                Base = Base < 0 ? T : 3;
              }
              if (Base < 0 || Base > 2)
                continue;
            }
            const int Index = 3 - Base - Distance;
            // The base and the distance by themselves are the sum: the fold
            // of two terms forms that address where it is added.
            if (Index == 0)
              continue;
            const MedVar Address = MedVar::makeConst(
                Table, PointerSize, ConstantAddressProvenance::DataAddress);
            // A switch names its selector as the operand of the addition
            // that holds it, so the index stays the operand it is, of an
            // operation that stays. A sum a register holds is a value of its
            // own, whatever reads it.
            if (Sum.Output.Kind == MedVar::Temp &&
                !readBeside(Sum.Output, Op)) {
              // The sum takes the address for its other term, and is the
              // whole.
              Inner->second->Inputs[2 - Index] = Address;
              const MedVar Whole = Op.Inputs[Inside];
              Op.Opcode = NdOp::COPY;
              Op.Inputs[0] = Whole;
              Op.NumInputs = 1;
            } else {
              // Another reader has the sum as it is.
              Op.Inputs[Inside] = Terms[Index];
              Op.Inputs[1 - Inside] = Address;
            }
            Formed = true;
          }
          if (Formed) {
            Changed = true;
            continue;
          }
        }
        // Reuse the ordinary address adjustment below, with the same
        // relocation and owner checks as an immediate distance.
        if (BaseInHand && !Func.SkippedSSA && Image->isCOFF() &&
            Image->is64Bit() && !Image->IsRelocatable &&
            TargetArch == Image->Arch && Op.Opcode == NdOp::INT_ADD &&
            Op.NumInputs == 2 && Plain(Op) && Op.Output.Size == PointerSize &&
            Op.Inputs[0].Size == PointerSize &&
            Op.Inputs[1].Size == PointerSize && (!A || !B)) {
          for (unsigned I = 0; I < 2; ++I) {
            const auto *Slot = imageDistanceSlot(Op.Inputs[1 - I]);
            if (!Slot)
              continue;
            const auto &Value = Op.Inputs[I];
            const auto *Held = Value.isConst() ? &Value : baseHeldBy(Value);
            if (!Held || !IsImageBase(*Held) ||
                isCodeAddressProvenance(Held->Provenance) ||
                Held->AddressOwnerVA != InvalidVA)
              continue;
            // A conditional move can choose which DWORD to load. Keep
            // the choice and the scalar load for their other readers.
            if (const auto *Choice = imageDefinition(*Slot, NdOp::SELECT, 3)) {
              const auto &Test = Choice->Inputs[0];
              if (Test.Size != 1 || Test.Id < 0 || Test.isConst() ||
                  Test.Kind == MedVar::Stack ||
                  Image->hasAuthenticatedFunctionEntryAt(Image->Base))
                continue;
              const auto Yes = imageDistance(Choice->Inputs[1]);
              const auto No = imageDistance(Choice->Inputs[2]);
              if (!Yes || !No)
                continue;
              const auto Address = [&](uint32_t RVA) {
                return MedVar::makeConst(
                    Image->Base + RVA, PointerSize,
                    ConstantAddressProvenance::DataAddress);
              };
              Op.Opcode = NdOp::SELECT;
              Op.Inputs[0] = Test;
              Op.Inputs[1] = Address(*Yes);
              Op.addInput(Address(*No));
              Changed = true;
              break;
            }
            const auto Offset = imageDistance(*Slot);
            if (!Offset)
              continue;
            (I ? B : A) = Describe(*Held);
            (I ? A : B) = Describe(MedVar::makeConst(
                *Offset, PointerSize, ConstantAddressProvenance::Scalar));
            break;
          }
          if (Op.Opcode == NdOp::SELECT)
            continue;
        }
        if (!A || !B)
          continue;

        // The operands' bytes, unsigned and signed.
        const uint16_t InSize = Op.Inputs[0].Size;
        const unsigned InBits = InSize > 0 && InSize < 8 ? InSize * 8u : 64u;
        const auto Unsigned = [&](uint64_t Value) {
          return InBits == 64 ? Value : Value & ((1ULL << InBits) - 1);
        };
        const auto Signed = [&](uint64_t Value) {
          return InBits == 64 ? static_cast<int64_t>(Value)
                              : static_cast<int64_t>(Value << (64 - InBits)) >>
                                    (64 - InBits);
        };
        uint64_t Result = 0;
        switch (Op.Opcode) {
        case NdOp::INT_LEFT:
          Result = B->Value >= InBits ? 0 : A->Value << B->Value;
          break;
        case NdOp::INT_RIGHT:
          Result = B->Value >= InBits ? 0 : Unsigned(A->Value) >> B->Value;
          break;
        case NdOp::INT_ASHR:
          Result = static_cast<uint64_t>(
              Signed(A->Value) >> (B->Value >= InBits ? InBits - 1 : B->Value));
          break;
        case NdOp::INT_EQUAL:
          Result = Unsigned(A->Value) == Unsigned(B->Value);
          break;
        case NdOp::INT_NOTEQUAL:
          Result = Unsigned(A->Value) != Unsigned(B->Value);
          break;
        case NdOp::INT_LESS:
          Result = Unsigned(A->Value) < Unsigned(B->Value);
          break;
        case NdOp::INT_SLESS:
          Result = Signed(A->Value) < Signed(B->Value);
          break;
        case NdOp::INT_LESSEQUAL:
          Result = Unsigned(A->Value) <= Unsigned(B->Value);
          break;
        case NdOp::INT_SLESSEQUAL:
          Result = Signed(A->Value) <= Signed(B->Value);
          break;
        case NdOp::INT_ADD:
          Result = A->Value + B->Value;
          break;
        case NdOp::INT_SUB:
          Result = A->Value - B->Value;
          break;
        case NdOp::INT_AND:
          Result = A->Value & B->Value;
          break;
        case NdOp::INT_OR:
          Result = A->Value | B->Value;
          break;
        case NdOp::INT_XOR:
          Result = A->Value ^ B->Value;
          break;
        case NdOp::INT_MULT:
          Result = A->Value * B->Value;
          break;
        default:
          continue;
        }

        uint16_t OutSz = Op.Output.Size;
        if (OutSz > 0 && OutSz < 8) {
          uint64_t Mask = (1ULL << (OutSz * 8)) - 1;
          Result &= Mask;
        }

        bool ResultHasAddressOrigin = false;
        uint16_t ConstantSize = Op.Output.Size;
        // An address less itself is 0 however the loader places it: the same
        // object, at the same offset, on both sides.
        const bool SameAddress = Op.Opcode == NdOp::INT_SUB &&
                                 A->Value == B->Value && A->HasAddressOrigin &&
                                 B->HasAddressOrigin &&
                                 A->AddressOwnerVA == B->AddressOwnerVA;
        if ((A->MayRelocate || B->MayRelocate) && !SameAddress) {
          // n32 carries a high-half ELF32 pointer sign-extended in a GPR.
          // Look up the ELF VA and retain the extension on the rebuilt pointer.
          if (hasMIPS32BitAddressIn64BitGPR(TargetArch) &&
              Op.Output.Size == 8 && int64_t(Result) < 0 &&
              llvm::isInt<32>(int64_t(Result))) {
            Result = uint32_t(Result);
            ConstantSize = PointerSize;
          }
          // Preserve expressions whose value depends on two independently
          // rebuilt symbols, or on pointer bit patterns. The one safe fold is
          // canonical address construction: address +/- a numeric displacement
          // that itself lands on another loader-recognized address. This keeps
          // AArch64 ADRP+ADD and equivalent PIC materialization compact while
          // preventing a later compare from observing a frozen link-time
          // distance.
          const bool OutputIsPointerWidth = Op.Output.Size == 0 ||
                                            PointerSize == 0 ||
                                            Op.Output.Size >= PointerSize;
          const bool CanonicalAddressAdjustment =
              ((Op.Opcode == NdOp::INT_ADD &&
                (A->HasAddressOrigin || A->HasAddressFragment) &&
                B->IsStableScalar) ||
               (Op.Opcode == NdOp::INT_ADD &&
                (B->HasAddressOrigin || B->HasAddressFragment) &&
                A->IsStableScalar) ||
               (Op.Opcode == NdOp::INT_SUB &&
                (A->HasAddressOrigin || A->HasAddressFragment) &&
                B->IsStableScalar)) &&
              OutputIsPointerWidth && Image &&
              // An ADRP + ADD reaching a verified linker symbol at VA
              // zero is complete. Keep this occurrence-local: ordinary
              // integer zero in the same image remains a null constant.
              (Image->isPotentiallyRelocatableAddress(Result) ||
               (!Result && Image->AArch64LinuxKernel &&
                Image->AArch64LinuxKernel->LinkerAddresses.contains(Result)));
          // The bits that a branch clears are clear in the address of a
          // function already, wherever a rebuilt image places it.
          const auto KeepsFunction = [&](const ConstantInfo &Address,
                                         const ConstantInfo &Mask) {
            return Op.Opcode == NdOp::INT_AND && Address.HasAddressOrigin &&
                   Mask.IsStableScalar && Unsigned(~Mask.Value) < BranchAlign &&
                   Result == Unsigned(Address.Value) && OutputIsPointerWidth &&
                   Image &&
                   (Image->findImportAt(Result) ||
                    Image->hasAuthenticatedFunctionEntryAt(Result,
                                                           SharedCodeOwners));
          };
          if (!CanonicalAddressAdjustment && !KeepsFunction(*A, *B) &&
              !KeepsFunction(*B, *A))
            continue;
          // A function plus a numeric displacement observes that function's
          // rebuilt address. Even if the old sum lies inside another code
          // owner, it cannot become that owner's independently placed symbol.
          const ConstantInfo &Base =
              (A->HasAddressOrigin || A->HasAddressFragment) ? *A : *B;
          // ADR supplies a complete address without classifying its target.
          // An entry established by the loader has the same identity here.
          if (Result != Base.Value &&
              (Base.Provenance == ConstantAddressProvenance::CodeAddress ||
               (Base.Provenance == ConstantAddressProvenance::Address &&
                !isOwnPC(Op, TargetArch, Base.Value) &&
                Image->hasAuthenticatedFunctionEntryAt(Base.Value,
                                                       SharedCodeOwners))))
            continue;
          ResultHasAddressOrigin = true;
        }

        Op.Opcode =
            ConstantSize == Op.Output.Size ? NdOp::COPY : NdOp::INT_SEXT;
        ConstantAddressProvenance ResultProvenance =
            ConstantAddressProvenance::Unknown;
        uint64_t ResultOwnerVA = InvalidVA;
        if (ResultHasAddressOrigin) {
          const ConstantInfo &Base =
              (A->HasAddressOrigin || A->HasAddressFragment) ? *A : *B;
          ResultOwnerVA = Base.AddressOwnerVA;
          if (Base.Provenance == ConstantAddressProvenance::DataAddress)
            ResultProvenance = ConstantAddressProvenance::DataAddress;
          else if (Base.Provenance == ConstantAddressProvenance::CodeAddress ||
                   isThumbFunctionPointer(*Image, Result, SharedCodeOwners))
            ResultProvenance = ConstantAddressProvenance::CodeAddress;
          else
            ResultProvenance = ConstantAddressProvenance::Address;
        } else if (SameAddress ||
                   (A->Provenance == ConstantAddressProvenance::Scalar &&
                    B->Provenance == ConstantAddressProvenance::Scalar))
          ResultProvenance = ConstantAddressProvenance::Scalar;
        Op.Inputs[0] = MedVar::makeConst(Result, ConstantSize, ResultProvenance,
                                         ResultOwnerVA);
        Op.NumInputs = 1;
        if (Image && Image->PEHeaderBytes && IsBase(Op.Inputs[0]))
          BaseInHand = true;
        Changed = true;
      }
    }
  }

  if (!isAVR(TargetArch) && Image && Image->isELF())
    recoverIndexedMemory(
        Func, *Image, SharedELFIndexedData, NextVarId,
        [&](const MedVar &V) { return Defs.lookup(keyOf(V)); },
        inDispatchTable);
  // An AVR data address indexed by a value too small to wrap.
  if (isAVR(TargetArch))
    foldAVRIndexedDataAddresses(
        Func, TargetArch, NextVarId,
        [&](const MedVar &V) { return Defs.lookup(keyOf(V)); });
}

} // namespace neverd
