//===- ImportCallee.h - The import a call address names --------*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// The import that a call to an address reaches, for the register summaries
/// and the prototypes that fix an import's entry reads.
///
//===----------------------------------------------------------------------===//

#ifndef NEVERD_IR_LOW_IMPORTCALLEE_H
#define NEVERD_IR_LOW_IMPORTCALLEE_H

#include "neverd/Limits.h"
#include "neverd/ir/FloatingCallArguments.h"
#include "neverd/ir/TargetRegInfo.h"
#include "neverd/ir/low/LowIR.h"
#include "neverd/ir/low/SourceFrameAnalysis.h"
#include "neverd/libc/LibCNames.h"
#include "neverd/libc/LibCResult.h"
#include "neverd/loader/BinaryImage.h"
#include "neverd/loader/SymbolDecoration.h"

#include "llvm/ADT/ArrayRef.h"
#include "llvm/ADT/STLFunctionalExtras.h"

#include <algorithm>
#include <cstdint>
#include <functional>
#include <map>
#include <optional>
#include <set>
#include <string>

namespace neverd {

/// The name of the import that a call to \p Addr reaches: through an
/// executable stub or an import address slot the import directory lists, or
/// through a pointer slot the loader binds to the import (an ELF GLOB_DAT or
/// JUMP_SLOT relocation, a Mach-O bind) with no addend.  Empty when \p Addr
/// names no import, as for a slot holding `import + addend` or one that two
/// imports claim.
inline std::string importCalleeName(const BinaryImage &Img, va_t Addr) {
  if (Img.functionHasBytePatch(Addr))
    return {};
  const ImportStorageSlotCollection Storage =
      Img.collectImportStorageSlot(Addr);
  if (Storage.Conflicts.count(Addr))
    return {};
  const auto It = Storage.Slots.find(Addr);
  if (It != Storage.Slots.end() && It->second.Addend != 0)
    return {};
  // A fully linked image can still have named storage slots, but no
  // executable veneer can resolve to an entry of an empty import table.
  // Avoid proving code ownership on every direct call in that case.
  if (const Import *Imp =
          Img.Imports.empty() ? nullptr : Img.findImportAt(Addr);
      Imp && !Imp->Name.empty()) {
    if (Imp->IATAddr == Addr && It != Storage.Slots.end() &&
        It->second.Name != Imp->Name)
      return {};
    return Imp->Name;
  }
  if (It != Storage.Slots.end())
    return It->second.Name;
  return {};
}

/// The C name of the import a call to \p Addr reaches, through its stub or
/// its slot, or empty.
inline std::string importCalleeCName(const BinaryImage &Img, va_t Addr) {
  if (Img.functionHasBytePatch(Addr))
    return {};
  std::string Name = importCalleeName(Img, Addr);
  if (Name.empty() && !Img.Imports.empty())
    if (const Import *Imp = Img.findImportStubAt(Addr))
      Name = Imp->Name;
  return Name.empty() ? Name : cNameOfSymbol(Name, Img.Format, Img.Arch).str();
}

/// Number of leading pointer arguments borrowed for the byte count in
/// the final argument, or zero for an unknown contract. Requires a proved
/// import binding. A caller using the returned address or overriding the
/// prototype cannot use this to establish nonescape.
unsigned importBytePointerCount(const BinaryImage &Image, va_t Address,
                                size_t Arity);

/// Whether the import a call to \p Addr reaches, through its stub or its
/// slot, is a compiler runtime routine that returns a double word on a target
/// of \p WordBytes registers (libc::returnsDoubleWord): `__udivti3` returns
/// RDX:RAX on x86-64.
inline bool importReturnsDoubleWord(const BinaryImage &Img, va_t Addr,
                                    unsigned WordBytes) {
  const std::string Name = importCalleeCName(Img, Addr);
  return !Name.empty() && libc::returnsDoubleWord(Name, WordBytes);
}

/// Whether the import a call to \p Addr reaches returns no record of
/// registers, as its C declaration says: nothing, a pointer, or one float in
/// the vector register.  Neither the call nor a stub that jumps to the import
/// returns more, whatever its callers read after it.
inline bool importDeclaresNoRecord(const BinaryImage &Img, va_t Addr) {
  const std::string Name = importCalleeCName(Img, Addr);
  if (Name.empty())
    return false;
  const libc::LibCVariant Variant = libc::libcVariantOf(Img);
  if (const std::optional<libc::LibCResult> Result =
          libc::libcResult(Name, Variant);
      Result && *Result != libc::LibCResult::Value)
    return true;
  const std::optional<libc::LibCArity> Arity =
      libc::libcArityForSymbol(Name, Variant);
  return Arity && libc::floatReturnBytes(*Arity);
}

/// Whether the import a call to \p Addr reaches returns a float or a double,
/// in the vector result register, as its C declaration or the arity tables
/// say.  Unknown for a routine neither knows, and for a complex result, whose
/// parts take that register in more than one way.  A long double is one only
/// under some ABIs, so it is unknown too, except where the System V x86 ABIs
/// return it on the x87 stack.
inline std::optional<bool> importReturnsFloat(const BinaryImage &Img,
                                              va_t Addr) {
  const std::string Name = importCalleeCName(Img, Addr);
  if (Name.empty())
    return std::nullopt;
  const bool X87LongDouble = (Img.Arch == Arch::X64 || Img.Arch == Arch::X86) &&
                             Img.abiFormat() != BinaryFormat::COFF;
  if (const libc::LibCPrototype *Prototype =
          libc::libcPrototype(Name, Img.abiFormat())) {
    if (Prototype->Return == "long double" && !X87LongDouble)
      return std::nullopt;
    return libc::floatReturnBytes(*Prototype) != 0;
  }
  const libc::LibCVariant Variant = libc::libcVariantOf(Img);
  if (const std::optional<libc::LibCArity> Arity =
          libc::libcArityForSymbol(Name, Variant)) {
    if (Arity->FpRetComplex || (Arity->FpRetLongDouble && !X87LongDouble))
      return std::nullopt;
    return libc::floatReturnBytes(*Arity) != 0;
  }
  const std::optional<libc::LibCResult> Result =
      libc::libcResult(Name, Variant);
  if (Result && *Result != libc::LibCResult::Value)
    return false;
  return std::nullopt;
}

/// Whether the import a call to \p Addr reaches, through its stub or its
/// slot, is a C library routine its prototype or the tables declare variadic.
/// Such a routine takes every floating argument as the double C promotes it
/// to.
inline bool importIsVariadic(const BinaryImage &Img, va_t Addr) {
  const std::string Name = importCalleeCName(Img, Addr);
  if (Name.empty())
    return false;
  if (const libc::LibCPrototype *Prototype =
          libc::libcPrototype(Name, Img.abiFormat()))
    return Prototype->Variadic;
  return libc::isKnownFunction(Name) &&
         libc::varArgFixedCount(Name, libc::libcVariantOf(Img)) > 0;
}

/// Every address a call reaches an import through: its executable stubs
/// and its import address slots.
inline std::set<va_t> importCallAddresses(const BinaryImage &Img) {
  std::set<va_t> Addresses;
  for (const auto &[Addr, Name] : Img.getImportAddressNames())
    Addresses.insert(Addr);
  return Addresses;
}

/// The constant address the value \p Var holds at op \p Index of \p Block
/// was loaded from: its last write before there, in the block or the chain
/// of single predecessors above it among \p Blocks, is a load from an address
/// that folds to a constant (`mov rax, [rip+slot]`).
struct LoadedCallSlotProof {
  std::function<std::optional<SourceFrameDefinition>(int, size_t)> Reload;
  std::function<bool(const LowOp &, const NdVar &)> Preserves;
  size_t *WorkRemaining = nullptr;
  /// An observational query may retain and cross exact alignment checks.
  /// Ordinary callable/relocation proofs keep their existing refusal.
  bool AllowAlignmentChecks = false;
  /// The cells the loader binds to an address of the image
  /// (BinaryImage::BoundObjectCells). A slot whose own address the code
  /// loaded from one is the slot at the address the cell holds, as
  /// position-independent code reaches an exported function pointer:
  /// `mov rax, [rip + hook@GOTPCREL]; call [rax]`.
  const std::map<va_t, va_t> *BoundCells = nullptr;
  /// A direct-call rewrite needs the exact loaded pointer, including
  /// its width and address space. Independent entries may bypass the
  /// definition even when the block has one ordinary predecessor.
  const LowFunc *DirectCallBody = nullptr;
};

/// The register an instruction keeps the bits of under a mask, and the
/// constant bits it sets over the rest, when Ops[\p Index] of \p Block ends
/// it as `r = (r & mask) | bits`: ARM's movt, whose `lo = r & 0xffff` and
/// `hi = imm16 << 16` it ORs, writes the high half of an address movw set.
/// Where a relocation names that address, the half is one constant, which
/// the instruction adds: without a bit in common the sum is the same.
struct MergedRegisterBits {
  NdVar Register;
  uint64_t KeptMask = 0;
  uint64_t Bits = 0;
};

inline std::optional<MergedRegisterBits>
mergedRegisterBits(const LowBlock &Block, size_t Index) {
  if (Index >= Block.Ops.size())
    return std::nullopt;
  const LowOp &Join = Block.Ops[Index];
  if ((Join.Opcode != NdOp::INT_OR && Join.Opcode != NdOp::INT_ADD) ||
      Join.NumInputs != 2 || !Join.Output.isReg() || !Join.Output.Size ||
      Join.Output.Size > 8)
    return std::nullopt;
  // The last write of a temporary before the join, in its instruction.
  const auto writeOf = [&](const NdVar &Var) -> const LowOp * {
    if (Var.isTemp())
      for (size_t J = Index; J-- > 0 && Block.Ops[J].Addr == Join.Addr;)
        if (const NdVar &Out = Block.Ops[J].Output;
            Out.isTemp() && Out.Offset == Var.Offset && Out.Size == Var.Size)
          return &Block.Ops[J];
    return nullptr;
  };
  // The bits a side of the join sets: a constant, or one shifted into place.
  const auto bitsOf = [&](const NdVar &Var) -> std::optional<uint64_t> {
    if (Var.isConst())
      return Var.Offset;
    const LowOp *Set = writeOf(Var);
    if (!Set || !Set->NumInputs || !Set->Inputs[0].isConst())
      return std::nullopt;
    if (Set->Opcode == NdOp::COPY && Set->NumInputs == 1)
      return Set->Inputs[0].Offset;
    if (Set->Opcode == NdOp::INT_LEFT && Set->NumInputs == 2 &&
        Set->Inputs[1].isConst() &&
        Set->Inputs[1].Offset < 8 * Join.Output.Size)
      return Set->Inputs[0].Offset << Set->Inputs[1].Offset;
    return std::nullopt;
  };
  const uint64_t Width = Join.Output.Size == 8
                             ? ~uint64_t{0}
                             : (uint64_t{1} << (8 * Join.Output.Size)) - 1;
  for (unsigned I = 0; I < 2; ++I) {
    const LowOp *And = writeOf(Join.Inputs[I]);
    if (!And || And->Opcode != NdOp::INT_AND || And->NumInputs != 2 ||
        !And->Inputs[0].isReg() ||
        And->Inputs[0].Offset != Join.Output.Offset ||
        And->Inputs[0].Size != Join.Output.Size || !And->Inputs[1].isConst())
      continue;
    const std::optional<uint64_t> Bits = bitsOf(Join.Inputs[1 - I]);
    const uint64_t KeptMask = And->Inputs[1].Offset & Width;
    // A bit both kept and set changes the kept value: two halves do not
    // merge so.
    if (!Bits || (*Bits & Width & KeptMask))
      continue;
    return MergedRegisterBits{Join.Output, KeptMask, *Bits & Width};
  }
  return std::nullopt;
}

inline std::optional<va_t>
loadedCallSlot(llvm::ArrayRef<LowBlock> Blocks, const LowBlock &Block,
               size_t Index, NdVar Var,
               const LoadedCallSlotProof *Proof = nullptr) {
  auto Same = [](const NdVar &A, const NdVar &B) {
    return A.Space == B.Space && A.Offset == B.Offset && A.Size == B.Size;
  };
  const LowBlock *Cur = &Block;
  if (Index >= Block.Ops.size())
    return std::nullopt;
  const LowFunc *Body = Proof ? Proof->DirectCallBody : nullptr;
  const uint16_t Width = Var.Size;
  if (Body && ((Width != sizeof(uint32_t) && Width != sizeof(uint64_t)) ||
               Proof->Reload || Proof->Preserves || Proof->BoundCells ||
               Proof->AllowAlignmentChecks))
    return std::nullopt;
  const uint64_t AddressMax =
      Width == sizeof(uint32_t) ? UINT32_MAX : UINT64_MAX;
  va_t Instruction = Block.Ops[Index].Addr;
  size_t End = Index;
  bool Loaded = false;
  uint64_t Addend = 0;
  // The slot's address was loaded from a cell (Proof->BoundCells), and what
  // the code added to it before the slot's own load.
  bool ThroughCell = false;
  uint64_t SlotAddend = 0;
  unsigned LiteralBits = 0;
  // The bits an instruction set over the address the rest of the walk
  // reaches, which it kept under the mask (mergedRegisterBits).
  std::optional<MergedRegisterBits> Merged;
  for (int Step = 0; Step < limits::kCallTargetSlotDepth; ++Step) {
    if (Loaded && Var.isConst()) {
      uint64_t Value = LiteralBits
                           ? Var.Offset & ((UINT64_C(1) << LiteralBits) - 1)
                           : Var.Offset;
      if (Merged)
        Value = (Value & Merged->KeptMask) | Merged->Bits;
      if (Body && (Value > AddressMax || Addend > AddressMax - Value ||
                   Width - 1U > AddressMax - Value - Addend))
        return std::nullopt;
      if (!ThroughCell)
        return static_cast<va_t>(Value + Addend);
      const auto Cell = Proof->BoundCells->find(Value + Addend);
      if (Cell == Proof->BoundCells->end())
        return std::nullopt;
      return static_cast<va_t>(Cell->second + SlotAddend);
    }
    if (!Var.isReg() && !Var.isTemp())
      return std::nullopt;
    const LowOp *Def = nullptr;
    for (size_t J = End; J-- > 0;) {
      if (Proof && Proof->WorkRemaining) {
        if (!*Proof->WorkRemaining)
          return std::nullopt;
        --*Proof->WorkRemaining;
      }
      const LowOp &Candidate = Cur->Ops[J];
      // LowIR temporaries belong to one instruction. Intrinsics require a
      // separate observational opt-in; calls require preservation evidence.
      if ((Var.isTemp() && Candidate.Addr != Instruction) ||
          (Candidate.Opcode == NdOp::INTRINSIC &&
           (!Proof || !Proof->AllowAlignmentChecks ||
            !isSourceFrameObservationGuard(Candidate))))
        return std::nullopt;
      if (Candidate.Opcode == NdOp::CALL ||
          Candidate.Opcode == NdOp::INDIR_CALL) {
        if (!Proof || !Proof->Preserves || !Proof->Preserves(Candidate, Var))
          return std::nullopt;
        continue;
      }
      const NdVar &Written = Candidate.Output;
      if (!Written.Size || Written.Space != Var.Space)
        continue;
      if (Written.Offset > UINT64_MAX - Written.Size ||
          Var.Offset > UINT64_MAX - Var.Size)
        return std::nullopt;
      if (Var.isTemp() ? Written.Offset != Var.Offset
                       : (Written.Offset >= Var.Offset + Var.Size ||
                          Var.Offset >= Written.Offset + Written.Size))
        continue;
      if (!Same(Written, Var))
        return std::nullopt;
      Def = &Candidate;
      End = J;
      Instruction = Candidate.Addr;
      break;
    }
    if (!Def) {
      if (Var.isTemp() || Cur->Preds.size() != 1 ||
          !Cur->ExceptionalPreds.empty())
        return std::nullopt;
      if (Body && (Cur->StartAddr == Body->Entry ||
                   Body->ModuleAnalysisRoots.count(Cur->StartAddr)))
        return std::nullopt;
      const int Pred = Cur->Preds.front();
      if (Body && Proof->WorkRemaining) {
        if (Blocks.size() > *Proof->WorkRemaining) {
          *Proof->WorkRemaining = 0;
          return std::nullopt;
        }
        *Proof->WorkRemaining -= Blocks.size();
      }
      auto It = std::find_if(Blocks.begin(), Blocks.end(),
                             [&](const LowBlock &B) { return B.Id == Pred; });
      if (It == Blocks.end() || (Body && !It->hasSucc(Cur->Id)))
        return std::nullopt;
      Cur = &*It;
      End = Cur->Ops.size();
      continue;
    }
    if (Def->NumInputs < 1)
      return std::nullopt;
    if (Body && (Def->MemoryAddressSpace != NdMemoryAddressSpace::Default ||
                 Def->MemoryOrdering != NdMemoryOrdering::None))
      return std::nullopt;
    if (!Loaded && Def->Opcode == NdOp::LOAD) {
      if (Body && (Def->NumInputs != 1 || Def->Output.Size != Width ||
                   Def->Inputs[0].Size < Width ||
                   Def->Inputs[0].Size > sizeof(uint64_t)))
        return std::nullopt;
      if (Proof && Proof->Reload && !Def->Inputs[0].isConst())
        if (const auto Source = Proof->Reload(Cur->Id, End)) {
          const auto Producer = std::find_if(
              Blocks.begin(), Blocks.end(),
              [&](const LowBlock &B) { return B.Id == Source->BlockId; });
          if (Producer == Blocks.end() ||
              Source->OperationIndex >= Producer->Ops.size())
            return std::nullopt;
          const auto &Original = Producer->Ops[Source->OperationIndex];
          if (Original.Addr != Source->Instruction ||
              Original.Seq != Source->Sequence ||
              Original.Output != Source->Output ||
              Original.Output.Size != Var.Size)
            return std::nullopt;
          Cur = &*Producer;
          End = Source->OperationIndex + 1;
          Instruction = Original.Addr;
          Var = Original.Output;
          continue;
        }
      Loaded = true;
      Var = Def->Inputs[0];
      continue;
    }
    // The slot's own address comes from a load: of a cell the loader binds
    // to it, which the rest of the walk must reach as a constant.
    if (Loaded && !ThroughCell && Def->Opcode == NdOp::LOAD && Proof &&
        Proof->BoundCells && !LiteralBits && !Merged) {
      ThroughCell = true;
      SlotAddend = Addend;
      Addend = 0;
      Var = Def->Inputs[0];
      continue;
    }
    if (Def->Opcode == NdOp::COPY && (Loaded || !Def->Inputs[0].isConst())) {
      if ((Body && Def->NumInputs != 1) ||
          ((LiteralBits || Body) && Def->Inputs[0].Size != Def->Output.Size))
        return std::nullopt;
      Var = Def->Inputs[0];
      continue;
    }
    // The i386 lifter widens a literal 32-bit memory address to its 64-bit
    // address temporary. Trace only same-width copies back to that literal;
    // arithmetic inside the extension needs its own width-aware proof.
    // An extension of the loaded callable itself is never accepted here.
    if (Loaded && !LiteralBits && !Merged && Def->Opcode == NdOp::INT_ZEXT &&
        Def->NumInputs == 1 && Def->Inputs[0].Size > 0 &&
        Def->Inputs[0].Size < Def->Output.Size && Def->Output.Size <= 8) {
      if (Body && Def->Inputs[0].Size != Width)
        return std::nullopt;
      LiteralBits = Def->Inputs[0].Size * 8;
      Var = Def->Inputs[0];
      continue;
    }
    if (Loaded && Def->Opcode == NdOp::INT_ADD && Def->NumInputs == 2 &&
        Def->Inputs[1].isConst() && !LiteralBits && !Merged) {
      if (Body && (Def->Inputs[0].Size != Def->Output.Size ||
                   Def->Inputs[1].Size != Def->Output.Size ||
                   Def->Inputs[1].Offset > AddressMax - Addend))
        return std::nullopt;
      Addend += Def->Inputs[1].Offset;
      Var = Def->Inputs[0];
      continue;
    }
    // An address whose high half ARM's movt wrote over the half movw set
    // (`movw r12, #lo; movt r12, #hi; ldr pc, [r12]`, an MSVC import
    // thunk): the walk follows the register the movt kept the low half of.
    // An addition the walk meets after would act on the kept half alone.
    if (!Body && Loaded && !LiteralBits && !Merged &&
        Def->Output.Size == Var.Size)
      if (const std::optional<MergedRegisterBits> Bits =
              mergedRegisterBits(*Cur, End)) {
        Merged = *Bits;
        Var = Bits->Register;
        continue;
      }
    return std::nullopt;
  }
  return std::nullopt;
}

inline std::optional<va_t>
loadedCallSlot(const LowFunc &F, const LowBlock &Block, size_t Index, NdVar Var,
               const LoadedCallSlotProof *Proof = nullptr) {
  return loadedCallSlot(llvm::ArrayRef<LowBlock>(F.Blocks), Block, Index, Var,
                        Proof);
}

struct ImportedCallSlotFacts {
  using Operation = std::pair<int, size_t>;
  std::map<Operation, va_t> Calls;
  std::map<Operation, SourceFrameDefinition> Reloads;
};

/// Extend ordinary import-slot lookup through preserved registers and exact
/// private spills. Complete independently authenticated declarations own call
/// effects; shared SourceFrameAnalysis owns reaching bytes and escape checks.
/// A fixed integer/stack ABI can establish register preservation, but does
/// not by itself prove that memory survived the call. TransferArgumentBytes
/// gives the size of the argument words of a known byte transfer: either
/// the exact callee pop or a register-only contract without a home area.
/// Neither supplies the length being copied. Keep the original runtime load.
ImportedCallSlotFacts importedCallSlotFacts(
    const LowFunc &Function, const BinaryImage &Image,
    const std::map<va_t, FloatingCallArguments> &Signatures,
    const std::map<va_t, va_t> *ArgumentSources = nullptr,
    llvm::function_ref<bool(va_t)> HasIntegerABI = {},
    llvm::function_ref<unsigned(va_t)> TransferArgumentBytes = {});

/// The function-pointer variable the indirect call \p Op goes through and the
/// routine whose arguments it passes, as \p ArgumentSources keys it by the
/// variable's address (collectPointerVariableCallees): the call's constant
/// slot, or the slot its target was loaded from, by a register or within
/// the call's own instruction. The slot's address may itself come from one
/// of \p BoundCells (BinaryImage::BoundObjectCells), as position-independent
/// code reaches a variable the image exports.
inline std::optional<std::pair<va_t, va_t>>
pointerVariableCallee(const std::map<va_t, va_t> *ArgumentSources,
                      llvm::ArrayRef<LowBlock> Blocks, const LowBlock &Block,
                      size_t Index, const LowOp &Op,
                      const std::map<va_t, va_t> *BoundCells = nullptr) {
  if (!ArgumentSources || ArgumentSources->empty() ||
      Op.Opcode != NdOp::INDIR_CALL || Op.NumInputs == 0)
    return std::nullopt;
  std::optional<va_t> Slot;
  if (Op.Inputs[0].isConst()) {
    Slot = Op.Inputs[0].Offset;
  } else if (Op.Inputs[0].isReg() || Op.Inputs[0].isTemp()) {
    LoadedCallSlotProof Proof;
    Proof.BoundCells =
        BoundCells && !BoundCells->empty() ? BoundCells : nullptr;
    Slot = loadedCallSlot(Blocks, Block, Index, Op.Inputs[0],
                          Proof.BoundCells ? &Proof : nullptr);
  }
  if (!Slot)
    return std::nullopt;
  const auto It = ArgumentSources->find(*Slot);
  if (It == ArgumentSources->end())
    return std::nullopt;
  return *It;
}

/// The routine alone.
inline std::optional<va_t> pointerVariableArgumentsFrom(
    const std::map<va_t, va_t> *ArgumentSources,
    llvm::ArrayRef<LowBlock> Blocks, const LowBlock &Block, size_t Index,
    const LowOp &Op, const std::map<va_t, va_t> *BoundCells = nullptr) {
  const auto Callee = pointerVariableCallee(ArgumentSources, Blocks, Block,
                                            Index, Op, BoundCells);
  return Callee ? std::optional(Callee->second) : std::nullopt;
}

/// The routine of this image a call to an import's stub or through its slot,
/// \p Target, reaches: the loader starts the slot of a symbol the image
/// defines itself at that routine (ownRoutineOfImport), which
/// \p ArgumentSources keys the slot to.  The call passes that routine's
/// arguments, not those of another module's routine its import would name,
/// unless the C library tables declare the import's own: an image's copy of
/// the unwinder's _Unwind_RaiseException takes what its declaration says,
/// which a summary of the copy's body only approximates.
inline std::optional<va_t>
importOwnRoutine(const BinaryImage &Img,
                 const std::map<va_t, va_t> *ArgumentSources, va_t Target) {
  if (!ArgumentSources || ArgumentSources->empty())
    return std::nullopt;
  // A slot is one a function-pointer variable's source names; any other
  // target, the stub its registration names.  Few calls reach either, so
  // neither lookup scans the import table for most.
  const Import *Imp = nullptr;
  if (ArgumentSources->count(Target)) {
    Imp = Img.findImportAt(Target);
    if (Imp && Imp->IATAddr != Target)
      Imp = nullptr;
  } else {
    Imp = Img.findImportStubAt(Target);
  }
  if (!Imp || !Imp->IATAddr)
    return std::nullopt;
  if (libc::libcArityForSymbol(Imp->Name, libc::libcVariantOf(Img),
                               getTargetRegInfo(Img.Arch).PointerSize) ||
      libc::libcPrototype(cNameOfStatedName(Imp->Name, Img.Format, Img.Arch),
                          Img.abiFormat()))
    return std::nullopt;
  const auto It = ArgumentSources->find(Imp->IATAddr);
  if (It == ArgumentSources->end() || It->second == Imp->IATAddr)
    return std::nullopt;
  return It->second;
}

} // namespace neverd

#endif // NEVERD_IR_LOW_IMPORTCALLEE_H
