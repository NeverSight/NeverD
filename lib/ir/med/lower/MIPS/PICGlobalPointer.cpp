//===- PICGlobalPointer.cpp - MIPS PIC entry GP projection ----------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//

#include "PICGlobalPointer.h"

#include "neverd/ArchSupport.h"
#include "neverd/ir/FloatingCallArguments.h"
#include "neverd/ir/Limits.h"
#include "neverd/ir/TargetRegInfo.h"
#include "neverd/ir/low/ImportCallee.h"
#include "neverd/ir/low/MIPS/MIPSIntrinsicShapes.h"
#include "neverd/ir/med/LowToMedError.h"
#include "neverd/libc/LibCArityPrototype.h"
#include "neverd/libc/LibCLibintl.h"
#include "neverd/libc/LibCNoWrite.h"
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
enum class Origin { Scalar, Entry, AdjustedEntry, LoadedTarget, Stack };
struct Value {
  uint64_t Bits;
  Origin Base;
  bool SignedWord;
  uint16_t Size = 0;

  bool operator==(const Value &) const = default;
};

using ValueMap = llvm::SmallDenseMap<uint64_t, Value, 8>;

struct EntryState {
  ValueMap GPRs;
  // A store outside the frame can change the import itself, even before
  // saving GP. A later spill cannot reestablish that call's contract.
  bool PrivateStores = false;
  // The exact word holding the linked GP relative to the entry SP.
  std::optional<int64_t> SavedGP;
};

bool intersect(EntryState &Into, const EntryState &Other) {
  llvm::SmallVector<uint64_t, 8> Remove;
  for (const auto &[Reg, V] : Into.GPRs) {
    const auto It = Other.GPRs.find(Reg);
    if (It == Other.GPRs.end() || It->second != V)
      Remove.push_back(Reg);
  }
  for (uint64_t Reg : Remove)
    Into.GPRs.erase(Reg);
  if (Into.PrivateStores && !Other.PrivateStores) {
    Into.PrivateStores = false;
    Into.SavedGP.reset();
    return true;
  }
  if (Into.SavedGP && Into.SavedGP != Other.SavedGP) {
    Into.SavedGP.reset();
    return true;
  }
  return !Remove.empty();
}

class EntryValues {
  EntryState State;
  ValueMap Temps;
  bool WordPointers;

  std::optional<Value> read(const NdVar &V) const {
    if (V.isConst() && !isAddressProvenance(V.Provenance))
      return Value{V.Offset, Origin::Scalar, false, V.Size};
    const auto &Values = V.isReg() ? State.GPRs : Temps;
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
    const bool Stack = A->Base == Origin::Stack || B->Base == Origin::Stack;
    const uint64_t Sum = A->Bits + B->Bits;
    return Value{Op.Output.Size == 4 ? uint32_t(Sum) : Sum,
                 Stack      ? Origin::Stack
                 : Relative ? Origin::AdjustedEntry
                            : Origin::Scalar,
                 false};
  }

  std::optional<int64_t> stackOffset(const NdVar &Var) const {
    if (Var.Size != sizeof(uint32_t))
      return std::nullopt;
    const auto V = read(Var);
    if (!V || V->Base != Origin::Stack)
      return std::nullopt;
    const int64_t Offset = llvm::SignExtend64<32>(V->Bits);
    if (Offset < -limits::ir::kSourceFrameAnalysisMaxFrame || Offset > 0)
      return std::nullopt;
    return Offset;
  }

  std::optional<int64_t> stackPointer() const {
    return stackOffset(NdVar::reg(mipsreg::SP, sizeof(uint32_t)));
  }

public:
  EntryValues(const EntryState &Incoming, bool WordPointers)
      : State(Incoming), WordPointers(WordPointers) {}

  const EntryState &state() const { return State; }
  void nextInstruction() { Temps.clear(); }

  bool linksTo(Arch Target, va_t Resume) const {
    const auto Link = read(NdVar::reg(mipsreg::RA, isMIPS64(Target) ? 8 : 4));
    return Link && Link->Base == Origin::Scalar && Link->Bits == Resume;
  }

  bool resumeCall(Arch Target, std::optional<va_t> Slot,
                  llvm::function_ref<bool(va_t)> PreservesFrame) {
    const auto &TRI = getTargetRegInfo(Target);
    if (State.PrivateStores) {
      const auto SP = stackPointer();
      const auto Alignment =
          guaranteedEntryStackAlignment(Target, BinaryFormat::ELF);
      if (!State.SavedGP || !SP || *SP % int64_t(Alignment) ||
          *State.SavedGP < *SP + TRI.CallStackArgumentBase || !Slot ||
          !PreservesFrame(*Slot))
        abandonFrame();
    }
    bool HasEntry = State.SavedGP.has_value();
    auto &GPRs = State.GPRs;
    for (auto It = GPRs.begin(); It != GPRs.end();) {
      const auto Reg = It++;
      if (Reg->first == mipsreg::SP && Reg->second.Base == Origin::Stack)
        continue;
      if (Reg->second.Base != Origin::LoadedTarget &&
          TRI.isCallPreserved(Reg->first, Reg->second.Size, BinaryFormat::ELF))
        HasEntry |= Reg->second.Base == Origin::Entry ||
                    Reg->second.Base == Origin::AdjustedEntry;
      else
        GPRs.erase(Reg);
    }
    return HasEntry;
  }

  void store(const LowOp &Op, uint64_t GP) {
    if (!State.PrivateStores)
      return;
    const auto At =
        Op.NumInputs == 2 ? stackOffset(Op.Inputs[0]) : std::nullopt;
    const auto SP = stackPointer();
    if (!At || !SP || *At < *SP || !Op.Inputs[1].Size)
      return abandonFrame();
    const int64_t End = *At + Op.Inputs[1].Size;
    if (End > 0)
      return abandonFrame();
    constexpr int64_t Word = sizeof(uint32_t);
    if (State.SavedGP && *At < *State.SavedGP + Word && *State.SavedGP < End)
      State.SavedGP.reset();
    if (*At % Word || Op.Inputs[1].Size != Word)
      return;
    const auto Source = read(Op.Inputs[1]);
    if (Source && Source->Base == Origin::AdjustedEntry && Source->Bits == GP)
      State.SavedGP = At;
  }

  void abandonFrame() {
    State.PrivateStores = false;
    State.SavedGP.reset();
  }

  std::optional<Value> write(const LowOp &Op, std::optional<va_t> Slot,
                             uint64_t GP) {
    auto V = Slot ? Value{*Slot, Origin::LoadedTarget, false} : result(Op);
    if (State.SavedGP && Op.Opcode == NdOp::LOAD && Op.NumInputs == 1 &&
        Op.Output.Size == sizeof(uint32_t) &&
        stackOffset(Op.Inputs[0]) == State.SavedGP)
      V = Value{GP, Origin::AdjustedEntry, false};
    auto &Values = Op.Output.isReg() ? State.GPRs : Temps;
    if (V) {
      V->Size = Op.Output.Size;
      Values[Op.Output.Offset] = *V;
    } else {
      Values.erase(Op.Output.Offset);
    }
    if (State.SavedGP && Op.Output.isReg() && Op.Output.Offset == mipsreg::SP) {
      const auto SP = stackPointer();
      if (!SP || *SP > *State.SavedGP)
        State.SavedGP.reset();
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
  EntryState Before;
  size_t Words;
};

/// The final register state follows the executed slot. A guarded unit also
/// publishes the state just before its slot for the annulled edge.
bool scanPrefix(const LowBlock &Block, Arch Target, uint64_t GP,
                llvm::ArrayRef<va_t> UnmappedGOTPageSlots, EntryValues &Values,
                BlockProof &Proof, std::optional<SkippedSlot> &Skipped,
                llvm::function_ref<bool(va_t)> StaticSlot,
                llvm::function_ref<bool(va_t)> PreservesFrame) {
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
        std::optional<va_t> Slot;
        if (StaticSlot && Op.Opcode == NdOp::INDIR_CALL && Op.NumInputs == 1 &&
            Op.Inputs[0].Size == GPRBytes) {
          Slot = Values.calledSlot(Op.Inputs[0]);
          if (Slot)
            Proof.StaticSlotCalls.emplace_back(I, *Slot);
        }
        if (!Values.resumeCall(Target, Slot, PreservesFrame))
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
                          Values.state(), Proof.Words.size());
          continue;
        }
        return Direct && I + 1 == Block.Ops.size() && Op.NumInputs &&
               Op.Inputs[0].isConst() && Op.Inputs[0].Offset == *Insn.Immediate;
      }
      if (Op.MemoryOrdering != NdMemoryOrdering::None ||
          Op.MemoryAddressSpace != NdMemoryAddressSpace::Default ||
          Op.Opcode == NdOp::ATOMIC_XCHG || Op.Opcode == NdOp::ATOMIC_ADD ||
          Op.Opcode == NdOp::ATOMIC_CMPXCHG)
        Values.abandonFrame();
      else if (Op.Opcode == NdOp::STORE)
        Values.store(Op, GP);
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
      auto V = Values.write(Op, Slot, GP);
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

// A declaration can supersede the library's argument count or widths.
// Only the original carriers justify using the library contract.
std::optional<FunctionSym>
matchingGNUPrototype(const BinaryImage &Image, const Import &Bound,
                     const FloatingCallArguments &Signature) {
  auto Prototype = libc::gnuImportPrototype(
      Bound.Name, libc::libcVariantOf(Image), Image.Arch);
  if (!Prototype)
    return std::nullopt;
  llvm::SmallVector<TypeRef, 4> Parameters;
  for (const auto &Param : Prototype->Params)
    Parameters.push_back(Param.second);
  if (floatingCallArguments(Image.Arch, Image.abiFormat(),
                            Prototype->ReturnType, Parameters) != Signature)
    return std::nullopt;
  return Prototype;
}

// These fixed o32 calls take only register arguments and cannot write
// through a caller-supplied pointer. They may still write their home area.
bool preservesO32Frame(
    const BinaryImage &Image, va_t Slot,
    llvm::function_ref<const FloatingCallArguments *(va_t)> OriginalSignature) {
  const auto *Signature = OriginalSignature(Slot);
  const auto *Bound = Image.findImportAt(Slot);
  if (!Signature || !Bound || Bound->IATAddr != Slot ||
      importCalleeName(Image, Slot) != Bound->Name)
    return false;
  const auto &Name = Bound->Name;
  // The scalar queries may set errno. None receives a caller address.
  if (!libc::writesNoMemory(Name) && Name != "getpid" && Name != "getppid" &&
      Name != "getpgrp" && Name != "sysconf" && Name != "isatty" &&
      Name != "__ctype_get_mb_cur_max" &&
      !libc::isGNUThreadStorageAccessor(Name))
    return false;
  return matchingGNUPrototype(Image, *Bound, *Signature).has_value() &&
         std::ranges::all_of(Signature->Scalars, [](const auto &Arg) {
           return Arg.Kind == SourceABICarrierKind::IntegerRegister;
         });
}

} // namespace

std::optional<LowFunc> projectMIPSPICGlobalPointer(
    const LowFunc &Function, const BinaryImage &Image,
    llvm::function_ref<bool(va_t)> StaticSlot,
    llvm::function_ref<const FloatingCallArguments *(va_t)> OriginalSignature,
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
    EntryState Incoming;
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
  Inputs[0].Incoming.GPRs[mipsreg::T9] = {
      SignedWordPointers ? uint64_t(llvm::SignExtend64<32>(EntryPointer))
                         : EntryPointer,
      Origin::Entry, SignedWordPointers, GPRBytes};
  const uint64_t GP = *Image.MIPS->PICGP;
  const bool Complete = Function.hasCompleteLiftCoverage() &&
                        Function.UnsafeIndirectBranchAddresses.empty();
  if (Complete && StaticSlot && OriginalSignature && isMIPSO32(Image.Arch) &&
      !isMIPS64(Image.Arch)) {
    Inputs[0].Incoming.PrivateStores = true;
    Inputs[0].Incoming.GPRs[mipsreg::SP] = {0, Origin::Stack, false, GPRBytes};
  }
  const auto PreservesFrame = [&](va_t Slot) {
    return preservesO32Frame(Image, Slot, OriginalSignature);
  };

  // Start with the first incoming path. Later paths can only remove facts,
  // so a changing loop carrier becomes unknown on its first disagreement.
  llvm::SmallSetVector<int, 8> Ready;
  Ready.insert(0);
  while (!Ready.empty()) {
    const int Id = Ready.pop_back_val();
    auto &In = Inputs.find(Id)->second;
    EntryValues Values(In.Incoming, WordPointers);
    const LowBlock &Block = Function.Blocks[Id];
    BlockProof Proof;
    std::optional<SkippedSlot> Skipped;
    const bool Full =
        scanPrefix(Block, Image.Arch, GP, Image.MIPS->UnmappedGOTPageSlots,
                   Values, Proof, Skipped, StaticSlot, PreservesFrame);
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
        const EntryState &Outgoing = Execute ? Values.state() : Skipped->Before;
        auto [At, New] = Inputs.try_emplace(Succ);
        auto &State = At->second;
        bool Changed = New;
        if (New)
          State.Incoming = Outgoing;
        else
          Changed = intersect(State.Incoming, Outgoing);
        // A branch to its own resume address still has two machine paths.
        if (Skip && Execute)
          Changed |= intersect(State.Incoming, Skipped->Before);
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

static const Import *originalImport(const BinaryImage &Image, va_t Entry,
                                    va_t Target,
                                    const std::map<va_t, va_t> *Sources,
                                    const std::set<va_t> *Overrides) {
  if (!Image.isELF() || Image.IsRelocatable ||
      Image.functionHasBytePatch(Entry) ||
      importOwnRoutine(Image, Sources, Target))
    return nullptr;
  const Import *Bound = Image.findImportAt(Target);
  if (!Bound)
    Bound = Image.findImportStubAt(Target);
  if (!Bound || !Bound->IATAddr ||
      Image.hasBytePatchIn(Bound->IATAddr, Image.getPointerSize()) ||
      (Overrides &&
       (Overrides->contains(Target) || Overrides->contains(Bound->IATAddr))) ||
      importCalleeName(Image, Target) != Bound->Name)
    return nullptr;
  return Bound;
}

std::optional<MIPSImportedBuffer>
mipsImportedBuffer(const BinaryImage &Image, va_t Entry, va_t Target,
                   uint32_t CallSiteId, const FloatingCallArguments &Signature,
                   const std::map<va_t, va_t> *Sources,
                   const std::set<va_t> *Overrides) {
  const auto *Bound = originalImport(Image, Entry, Target, Sources, Overrides);
  if (!Bound)
    return std::nullopt;
  const auto &Name = Bound->Name;
  const bool Mask = Name == "sigprocmask" || Name == "pthread_sigmask";
  if (!Mask && Name != "sigemptyset" && Name != "sigfillset" &&
      Name != "sigpending" && Name != "sigaddset" && Name != "sigdelset" &&
      Name != "sigismember")
    return std::nullopt;
  if (!matchingGNUPrototype(Image, *Bound, Signature))
    return std::nullopt;
  // The GNU user-space sigset_t is 1024 bits of unsigned long words on
  // o32, n32 and n64. The smaller kernel mask is not the caller's object.
  constexpr uint16_t SignalSetBytes = 128;
  const auto Alignment = static_cast<uint16_t>(Image.getPointerSize());
  if (Mask)
    return MIPSImportedBuffer{CallSiteId, 2, 2, 3, SignalSetBytes, Alignment};
  const uint8_t Writable = Name == "sigismember" ? 0 : 1;
  return MIPSImportedBuffer{CallSiteId,     1,        1, Writable,
                            SignalSetBytes, Alignment};
}

std::optional<MIPSImportedPointer::Kind>
mipsImportedPointerOrigin(const BinaryImage &Image, va_t Entry, va_t Target,
                          const FloatingCallArguments &Signature,
                          const std::map<va_t, va_t> *Sources,
                          const std::set<va_t> *Overrides) {
  const auto *Bound = originalImport(Image, Entry, Target, Sources, Overrides);
  if (!Bound)
    return std::nullopt;
  const auto Prototype = matchingGNUPrototype(Image, *Bound, Signature);
  if (!Prototype)
    return std::nullopt;
  if (Prototype->ReturnedParameter == 0)
    return MIPSImportedPointer::Destination;
  if (libc::libintlFormatArguments(Bound->Name))
    return MIPSImportedPointer::Message;
  if (libc::byteSearchArguments(Bound->Name))
    return MIPSImportedPointer::Match;
  if (libc::isGNUThreadStorageAccessor(Bound->Name))
    return MIPSImportedPointer::LibraryStorage;
  if (libc::isStandardAllocation(Bound->Name))
    return MIPSImportedPointer::Allocation;
  return std::nullopt;
}

} // namespace neverd
