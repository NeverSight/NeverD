//===- PICGlobalPointer.cpp - MIPS PIC entry GP projection ----------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//

#include "PICGlobalPointer.h"

#include "neverd/ir/FloatingCallArguments.h"
#include "neverd/ir/TargetRegInfo.h"
#include "neverd/ir/low/ImportCallee.h"
#include "neverd/ir/low/MIPS/MIPSIntrinsicShapes.h"
#include "neverd/ir/med/LowToMedError.h"
#include "neverd/libc/LibCArityPrototype.h"
#include "neverd/libc/LibCLibintl.h"
#include "neverd/libc/LibCVariant.h"
#include "neverd/lift/MIPS/MIPSRegs.h"
#include "neverd/loader/ELF/MIPSGPAnchor.h"
#include "neverd/support/BinaryEncoding.h"

#include "llvm/ADT/ArrayRef.h"
#include "llvm/ADT/DenseMap.h"
#include "llvm/ADT/DenseSet.h"
#include "llvm/ADT/SetVector.h"
#include "llvm/ADT/SmallVector.h"
#include "llvm/Support/MathExtras.h"

#include <algorithm>

namespace neverd {
namespace {

/// A loaded target carries the address of its slot, never its runtime bits.
enum class Origin { Scalar, Entry, AdjustedEntry, LoadedTarget };
struct Value {
  uint64_t Bits;
  Origin Base;
  bool SignedWord;
  uint16_t Size = 0;

  bool operator==(const Value &) const = default;
};

using Registers = llvm::SmallDenseMap<uint64_t, Value, 8>;

bool intersect(Registers &Into, const Registers &Other) {
  llvm::SmallVector<uint64_t, 8> Remove;
  for (const auto &[Reg, V] : Into) {
    const auto It = Other.find(Reg);
    if (It == Other.end() || It->second != V)
      Remove.push_back(Reg);
  }
  for (uint64_t Reg : Remove)
    Into.erase(Reg);
  return !Remove.empty();
}

class EntryValues {
  Registers GPRs, Temps;
  bool WordPointers;

  std::optional<Value> read(const NdVar &V) const {
    if (V.isConst() && !isAddressProvenance(V.Provenance))
      return Value{V.Offset, Origin::Scalar, false, V.Size};
    const auto &Values = V.isReg() ? GPRs : Temps;
    auto It = Values.find(V.Offset);
    if ((!V.isReg() && !V.isTemp()) || It == Values.end() ||
        It->second.Size != V.Size)
      return std::nullopt;
    return It->second;
  }

  std::optional<Value> result(const LowOp &Op) const {
    if (!Op.NumInputs)
      return std::nullopt;
    auto A = read(Op.Inputs[0]);
    if (!A)
      return std::nullopt;
    if (Op.Opcode == NdOp::COPY && Op.Output.Size == Op.Inputs[0].Size)
      return A;
    if (A->Base == Origin::LoadedTarget) {
      // LW in n32 sign extends the pointer, not the slot key. LWU and
      // arithmetic on the loaded value cannot prove the same target.
      if (WordPointers && Op.Opcode == NdOp::INT_SEXT && Op.NumInputs == 1 &&
          Op.Inputs[0].Size == 4 && Op.Output.Size == 8)
        return Value{A->Bits, Origin::LoadedTarget, true};
      return std::nullopt;
    }
    if (Op.Opcode == NdOp::INT_SEXT && Op.Inputs[0].Size == 4 &&
        Op.Output.Size == 8 && (WordPointers || A->Base == Origin::Scalar))
      return Value{uint64_t(llvm::SignExtend64<32>(A->Bits)), A->Base, true};
    if (Op.NumInputs != 2)
      return std::nullopt;
    if (Op.Opcode == NdOp::SUBBYTES && Op.Inputs[0].Size == 8 &&
        Op.Output.Size == 4 && Op.Inputs[1].isConst() && !Op.Inputs[1].Offset &&
        (WordPointers || A->Base == Origin::Scalar))
      return Value{uint32_t(A->Bits), A->Base, false};
    if (Op.Opcode != NdOp::INT_ADD ||
        (Op.Output.Size != 8 && Op.Output.Size != 4))
      return std::nullopt;
    const auto B = read(Op.Inputs[1]);
    if (!B || B->Base == Origin::LoadedTarget ||
        (A->Base != Origin::Scalar && B->Base != Origin::Scalar))
      return std::nullopt;
    const bool Relative =
        A->Base != Origin::Scalar || B->Base != Origin::Scalar;
    if (Op.Output.Size == 4 && Relative && !WordPointers)
      return std::nullopt;
    // Adding zero preserves both the entry identity and any proven sign
    // extension, including a DADDU used to save the incoming register.
    if (B->Base != Origin::Scalar && Op.Inputs[0].isConst() && !A->Bits)
      return B;
    if (A->Base != Origin::Scalar && Op.Inputs[1].isConst() && !B->Bits)
      return A;
    const uint64_t Sum = A->Bits + B->Bits;
    return Value{Op.Output.Size == 4 ? uint32_t(Sum) : Sum,
                 Relative ? Origin::AdjustedEntry : Origin::Scalar, false};
  }

public:
  EntryValues(const Registers &Incoming, bool WordPointers)
      : GPRs(Incoming), WordPointers(WordPointers) {}

  const Registers &registers() const { return GPRs; }
  void nextInstruction() { Temps.clear(); }

  bool linksTo(Arch Target, va_t Resume) const {
    const auto Link = read(NdVar::reg(mipsreg::RA, isMIPS64(Target) ? 8 : 4));
    return Link && Link->Base == Origin::Scalar && Link->Bits == Resume;
  }

  bool resumeCall(Arch Target) {
    const auto &TRI = getTargetRegInfo(Target);
    bool HasEntry = false;
    for (auto It = GPRs.begin(); It != GPRs.end();) {
      const auto Reg = It++;
      if (Reg->second.Base != Origin::LoadedTarget &&
          TRI.isCallPreserved(Reg->first, Reg->second.Size, BinaryFormat::ELF))
        HasEntry |= Reg->second.Base != Origin::Scalar;
      else
        GPRs.erase(Reg);
    }
    return HasEntry;
  }

  std::optional<Value> write(const LowOp &Op, std::optional<va_t> Slot) {
    auto V = Slot ? Value{*Slot, Origin::LoadedTarget, false} : result(Op);
    auto &Values = Op.Output.isReg() ? GPRs : Temps;
    if (V) {
      V->Size = Op.Output.Size;
      Values[Op.Output.Offset] = *V;
    } else {
      Values.erase(Op.Output.Offset);
    }
    return V;
  }

  std::optional<uint64_t> knownWord(const NdVar &V) const {
    auto A = read(V);
    if (A && (A->Base == Origin::Entry || A->Base == Origin::AdjustedEntry) &&
        A->SignedWord)
      return A->Bits;
    return std::nullopt;
  }

  std::optional<va_t> calledSlot(const NdVar &Target) const {
    const auto V = read(Target);
    if (V && V->Base == Origin::LoadedTarget &&
        (!WordPointers || Target.Size == 4 || V->SignedWord))
      return V->Bits;
    return std::nullopt;
  }

  std::optional<va_t> linkedSlot(const NdVar &Address, unsigned Bytes) const {
    if (Bytes != (WordPointers ? 4u : 8u))
      return std::nullopt;
    const auto V = read(Address);
    if (!V || V->Base != Origin::AdjustedEntry)
      return std::nullopt;
    if (!WordPointers)
      return V->Size == 8 ? std::optional<va_t>(V->Bits) : std::nullopt;
    if (V->Size != 4 &&
        (V->Size != 8 || uint64_t(llvm::SignExtend64<32>(V->Bits)) != V->Bits))
      return std::nullopt;
    return uint32_t(V->Bits);
  }

  bool readsGOTPage(const NdVar &Address, unsigned Bytes,
                    llvm::ArrayRef<va_t> Slots) const {
    const auto V = read(Address);
    if (!V || V->Base != Origin::AdjustedEntry)
      return false;
    const va_t Start = WordPointers ? uint32_t(V->Bits) : V->Bits;
    const auto Next = std::lower_bound(Slots.begin(), Slots.end(), Start);
    return (Next != Slots.end() && *Next - Start < Bytes) ||
           (Next != Slots.begin() && Start - Next[-1] < (WordPointers ? 4 : 8));
  }
};

struct BlockProof {
  llvm::SmallVector<std::pair<size_t, uint64_t>, 4> Words;
  llvm::SmallVector<size_t, 1> Writes;
  llvm::SmallVector<std::pair<size_t, va_t>, 0> StaticSlotLoads;
  llvm::SmallVector<std::pair<size_t, va_t>, 0> StaticSlotCalls;
  size_t RequiredWords = 0;
  bool ReadsUnmappedGOTPage = false;
  // Each edge records how many checks can execute before taking it.
  llvm::SmallVector<std::pair<int, size_t>, 2> Edges;
};

struct SkippedSlot {
  va_t Resume, Taken;
  Registers Before;
  size_t Words;
};

/// The final register state follows the executed slot. A guarded unit also
/// publishes the state just before its slot for the annulled edge.
bool scanPrefix(const LowBlock &Block, Arch Target, uint64_t GP,
                llvm::ArrayRef<va_t> UnmappedGOTPageSlots, EntryValues &Values,
                BlockProof &Proof, std::optional<SkippedSlot> &Skipped,
                llvm::function_ref<bool(va_t)> StaticSlot) {
  const uint16_t GPRBytes = isMIPS64(Target) ? 8 : 4;
  const bool SignedWordPointers = hasMIPS32BitAddressIn64BitGPR(Target);
  size_t End = 0;
  for (const auto &Insn : Block.InstructionBoundaries) {
    const bool Direct =
        Insn.Control == LowInstructionControl::Branch && Insn.Immediate &&
        !hasLowInstructionControlFlag(Insn.ControlFlags,
                                      LowInstructionControlFlag::Indirect);
    const bool Call =
        Insn.Control == LowInstructionControl::Call &&
        !hasLowInstructionControlFlag(Insn.ControlFlags,
                                      LowInstructionControlFlag::NoReturn);
    const bool Return = Insn.Control == LowInstructionControl::Return;
    if (Insn.Mode == InstructionMode::MIPS16 ||
        (Insn.Control != LowInstructionControl::None && !Direct && !Call &&
         !Return) ||
        Insn.FirstOp != End || Insn.OpCount > Block.Ops.size() - End)
      return false;
    End += Insn.OpCount;
    if (Call &&
        (!Insn.OpCount || (Block.Ops[End - 1].Opcode != NdOp::CALL &&
                           Block.Ops[End - 1].Opcode != NdOp::INDIR_CALL)))
      return false;
    Values.nextInstruction();
    bool WritesLink = false;
    for (size_t I = Insn.FirstOp; I < End; ++I) {
      const LowOp &Op = Block.Ops[I];
      if (Op.Opcode == NdOp::RETURN)
        return false;
      if (Op.Opcode == NdOp::CALL || Op.Opcode == NdOp::INDIR_CALL) {
        // The link write and the executed delay slot precede the transfer.
        const va_t Resume =
            serializeCodePointer(Insn.Address + Insn.Size, Target, Insn.Mode);
        if (!Call || !WritesLink || I + 1 != End ||
            !Values.linksTo(Target, Resume))
          return false;
        // The JALR snapshot belongs to this call, even when there is no
        // surviving entry-relative register after it (notably o32 GP).
        if (StaticSlot && Op.Opcode == NdOp::INDIR_CALL && Op.NumInputs == 1 &&
            Op.Inputs[0].Size == GPRBytes)
          if (auto Slot = Values.calledSlot(Op.Inputs[0]))
            Proof.StaticSlotCalls.emplace_back(I, *Slot);
        if (!Values.resumeCall(Target))
          return false;
        continue;
      }
      if (Op.Opcode == NdOp::INTRINSIC) {
        if (Op.NumInputs && Op.Inputs[0].isConst() &&
            Op.Inputs[0].Offset == unsigned(Intrinsic::RequireAligned))
          continue;
        if (!mipsScalarLowShapeIsValid(Op, Target) ||
            Op.Inputs[0].Offset != unsigned(Intrinsic::MIPSRequireWord))
          return false;
        if (auto Bits = Values.knownWord(Op.Inputs[1]))
          Proof.Words.emplace_back(I, *Bits);
        continue;
      }
      if (Op.Opcode == NdOp::BRANCH || Op.Opcode == NdOp::COND_BR) {
        if (Direct && Op.Opcode == NdOp::COND_BR && Insn.DelaySlot &&
            hasLowInstructionControlFlag(
                Insn.ControlFlags,
                LowInstructionControlFlag::InstructionGuard) &&
            I + 1 == Insn.FirstOp + Insn.DelaySlot->FirstOp) {
          Skipped.emplace(Insn.Address + Insn.Size, *Insn.Immediate,
                          Values.registers(), Proof.Words.size());
          continue;
        }
        return Direct && I + 1 == Block.Ops.size() && Op.NumInputs &&
               Op.Inputs[0].isConst() && Op.Inputs[0].Offset == *Insn.Immediate;
      }
      if (!Op.Output.isReg() && !Op.Output.isTemp())
        continue;
      std::optional<va_t> Slot;
      if (StaticSlot && Op.Opcode == NdOp::LOAD && Op.NumInputs == 1 &&
          Op.MemoryOrdering == NdMemoryOrdering::None &&
          Op.MemoryAddressSpace == NdMemoryAddressSpace::Default)
        if (const auto Key = Values.linkedSlot(Op.Inputs[0], Op.Output.Size);
            Key && StaticSlot(*Key)) {
          Slot = *Key;
          Proof.StaticSlotLoads.emplace_back(I, *Key);
        }
      if (Op.Opcode == NdOp::LOAD && !UnmappedGOTPageSlots.empty() &&
          Values.readsGOTPage(Op.Inputs[0], Op.Output.Size,
                              UnmappedGOTPageSlots))
        Proof.ReadsUnmappedGOTPage = true;
      auto V = Values.write(Op, Slot);
      if (Call && Op.Output.isReg() && Op.Output.Offset == mipsreg::RA &&
          Op.Output.Size == GPRBytes &&
          (!Insn.DelaySlot || I < Insn.FirstOp + Insn.DelaySlot->FirstOp))
        WritesLink = true;
      if (!V || V->Base != Origin::AdjustedEntry || V->Bits != GP ||
          (SignedWordPointers && !V->SignedWord) || !Op.Output.isReg() ||
          Op.Output.Size != GPRBytes || Op.Opcode != NdOp::COPY)
        continue;

      Proof.Writes.push_back(I);
      Proof.RequiredWords = Proof.Words.size();
    }
    if (Direct)
      return false;
  }
  return Block.hasInstructionBoundaries() && End == Block.Ops.size();
}

} // namespace

std::optional<LowFunc> projectMIPSPICGlobalPointer(
    const LowFunc &Function, const BinaryImage &Image,
    llvm::function_ref<bool(va_t)> StaticSlot,
    llvm::function_ref<void(int, size_t, va_t)> RecordCall) {
  if (!Image.MIPS || !Image.MIPS->PICGP || Function.Blocks.empty())
    return std::nullopt;
  const LowBlock &Entry = Function.Blocks.front();
  if (Entry.StartAddr != Function.Entry || !Entry.ExceptionalPreds.empty())
    return std::nullopt;
  const auto Mode = Image.instructionModeAt(Function.Entry);
  if (!Mode || *Mode == InstructionMode::MIPS16)
    return std::nullopt;

  struct Input {
    Registers GPRs;
    size_t Predecessors = 0;
    BlockProof Proof;
  };
  llvm::SmallDenseMap<int, Input, 2> Inputs;
  const uint16_t GPRBytes = isMIPS64(Image.Arch) ? 8 : 4;
  const bool SignedWordPointers = hasMIPS32BitAddressIn64BitGPR(Image.Arch);
  const bool WordPointers = Image.getPointerSize() == 4;
  // The linker displacement includes the ISA bit of the callable entry in $t9.
  const uint64_t EntryPointer =
      serializeCodePointer(Function.Entry, Image.Arch, *Mode);
  Inputs[0].GPRs[mipsreg::T9] = {
      SignedWordPointers ? uint64_t(llvm::SignExtend64<32>(EntryPointer))
                         : EntryPointer,
      Origin::Entry, SignedWordPointers, GPRBytes};
  const uint64_t GP = *Image.MIPS->PICGP;
  const bool Complete = Function.hasCompleteLiftCoverage() &&
                        Function.UnsafeIndirectBranchAddresses.empty();

  // Start with the first incoming path. Later paths can only remove facts,
  // so a changing loop carrier becomes unknown on its first disagreement.
  llvm::SmallSetVector<int, 8> Ready;
  Ready.insert(0);
  while (!Ready.empty()) {
    const int Id = Ready.pop_back_val();
    auto &In = Inputs.find(Id)->second;
    EntryValues Values(In.GPRs, WordPointers);
    const LowBlock &Block = Function.Blocks[Id];
    BlockProof Proof;
    std::optional<SkippedSlot> Skipped;
    const bool Full =
        scanPrefix(Block, Image.Arch, GP, Image.MIPS->UnmappedGOTPageSlots,
                   Values, Proof, Skipped, StaticSlot);
    if (Complete && (Full || Skipped)) {
      for (int Succ : Block.Succs) {
        const auto &Next = Function.Blocks[Succ];
        if (!Next.ExceptionalPreds.empty() ||
            (Succ != 0 &&
             (Function.ModuleAnalysisRoots.contains(Next.StartAddr) ||
              Function.OrdinaryModuleAnalysisRoots.contains(Next.StartAddr))))
          continue;
        const bool Skip = Skipped && Next.StartAddr == Skipped->Resume;
        const bool Execute = !Skipped || Next.StartAddr == Skipped->Taken;
        if ((Execute && !Full) || (!Skip && !Execute))
          continue;
        const Registers &Outgoing =
            Execute ? Values.registers() : Skipped->Before;
        auto [At, New] = Inputs.try_emplace(Succ);
        auto &State = At->second;
        bool Changed = New;
        if (New)
          State.GPRs = Outgoing;
        else
          Changed = intersect(State.GPRs, Outgoing);
        // A branch to its own resume address still has two machine paths.
        if (Skip && Execute)
          Changed |= intersect(State.GPRs, Skipped->Before);
        if (Changed)
          Ready.insert(Succ);
        Proof.Edges.emplace_back(Succ,
                                 Execute ? Proof.Words.size() : Skipped->Words);
      }
    }
    Inputs.find(Id)->second.Proof = std::move(Proof);
  }

  // Count the final edges. A loop may initially carry an entry-relative
  // register through a call, then lose it when the back edge arrives.
  // Its earlier continuation must no longer justify a successor.
  for (const auto &[Id, State] : Inputs)
    for (const auto &[Succ, Words] : State.Proof.Edges)
      ++Inputs.find(Succ)->second.Predecessors;

  // An opaque predecessor (for example a separate entry) can
  // arrive with every entry-derived register clobbered. No descendant can
  // reconstruct entry provenance from a scalar alone.
  for (const auto &[Id, State] : Inputs)
    if (State.Predecessors != Function.Blocks[Id].Preds.size())
      Ready.insert(Id);
  while (!Ready.empty()) {
    auto At = Inputs.find(Ready.pop_back_val());
    if (At == Inputs.end())
      continue;
    for (const auto &[Succ, Words] : At->second.Proof.Edges)
      Ready.insert(Succ);
    Inputs.erase(At);
  }

  for (const auto &[Id, State] : Inputs) {
    if (State.Proof.ReadsUnmappedGOTPage)
      throw LowToMedConversionError(
          "MIPS static GOT page load requires a relocatable page and offset");
    if (!State.Proof.Writes.empty())
      Ready.insert(Id);
  }
  if (Ready.empty())
    return std::nullopt;
  // Only discharge n32 word checks preceding a proved GP write. On a
  // skipped edge the checks in the slot belong solely to the taken path.
  llvm::SmallDenseSet<int, 8> Needed(Ready.begin(), Ready.end());
  while (!Ready.empty()) {
    int Id = Ready.pop_back_val();
    for (int Pred : Function.Blocks[Id].Preds) {
      auto &Proof = Inputs.find(Pred)->second.Proof;
      for (const auto &[Succ, Words] : Proof.Edges)
        if (Succ == Id)
          Proof.RequiredWords = std::max(Proof.RequiredWords, Words);
      if (Needed.insert(Pred).second)
        Ready.insert(Pred);
    }
  }

  LowFunc Projected = Function;
  const auto Anchor = mipsPICGPAnchor(Image, GP);
  const NdVar LinkedGP = Anchor ? NdVar::dataAddress(GP, GPRBytes, *Anchor)
                                : NdVar::address(GP, GPRBytes);
  for (int Id : Needed) {
    const auto &Proof = Inputs.find(Id)->second.Proof;
    auto &Ops = Projected.Blocks[Id].Ops;
    for (size_t I : Proof.Writes)
      Ops[I].Inputs[0] = LinkedGP;
    for (const auto &[Index, Bits] :
         llvm::ArrayRef(Proof.Words).take_front(Proof.RequiredWords))
      Ops[Index].Inputs[1] = NdVar::scalar(Bits, 8);
  }
  // Keep the runtime load. Only its address follows from the same entry t9
  // and preserved GP provenance admitted on every predecessor above.
  if (StaticSlot)
    for (const auto &[Id, State] : Inputs) {
      for (const auto &[Index, Slot] : State.Proof.StaticSlotLoads) {
        auto &Address = Projected.Blocks[Id].Ops[Index].Inputs[0];
        const uint64_t Bits = WordPointers && Address.Size == 8
                                  ? llvm::SignExtend64<32>(Slot)
                                  : Slot;
        Address = NdVar::dataAddress(Bits, Address.Size, Slot);
      }
      if (Complete && RecordCall)
        for (const auto &[Index, Slot] : State.Proof.StaticSlotCalls)
          RecordCall(Function.Blocks[Id].Id, Index, Slot);
    }
  return Projected;
}

std::optional<MIPSImportedPointer::Kind>
mipsImportedPointerOrigin(const BinaryImage &Image, va_t Entry, va_t Target,
                          const FloatingCallArguments &Signature,
                          const std::map<va_t, va_t> *Sources,
                          const std::set<va_t> *Overrides) {
  if (!Image.isELF() || Image.IsRelocatable ||
      Image.functionHasBytePatch(Entry) ||
      importOwnRoutine(Image, Sources, Target))
    return std::nullopt;
  const Import *Bound = Image.findImportAt(Target);
  if (!Bound)
    Bound = Image.findImportStubAt(Target);
  if (!Bound || !Bound->IATAddr ||
      Image.hasBytePatchIn(Bound->IATAddr, Image.getPointerSize()) ||
      (Overrides &&
       (Overrides->contains(Target) || Overrides->contains(Bound->IATAddr))) ||
      importCalleeName(Image, Target) != Bound->Name)
    return std::nullopt;
  const auto Prototype = libc::gnuScalarPrototype(
      Bound->Name, libc::libcVariantOf(Image), Image.getPointerSize());
  if (!Prototype)
    return std::nullopt;
  // A declaration can supersede the library's argument count or widths.
  // A proof of the result's origin must see all the original carriers.
  llvm::SmallVector<TypeRef, 4> Parameters;
  for (const auto &Param : Prototype->Params)
    Parameters.push_back(Param.second);
  if (floatingCallArguments(Image.Arch, Image.abiFormat(),
                            Prototype->ReturnType, Parameters) != Signature)
    return std::nullopt;
  if (Prototype->ReturnedParameter == 0)
    return MIPSImportedPointer::Destination;
  if (libc::libintlFormatArguments(Bound->Name))
    return MIPSImportedPointer::Message;
  if (libc::isStandardAllocation(Bound->Name))
    return MIPSImportedPointer::Allocation;
  return std::nullopt;
}

} // namespace neverd
