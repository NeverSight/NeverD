//===- MIPSPICGlobalPointer.cpp - Entry-relative GP facts ----------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// Meet entry-relative register values at LowIR edges, accounting for
/// executed and annulled delay slots and the target captured before JALR.
///
//===----------------------------------------------------------------------===//

#include "neverd/ir/low/MIPS/MIPSPICGlobalPointer.h"

#include "neverd/ArchSupport.h"
#include "neverd/ir/Limits.h"
#include "neverd/ir/TargetRegInfo.h"
#include "neverd/ir/low/MIPS/MIPSControlTarget.h"
#include "neverd/ir/low/MIPS/MIPSIntrinsicShapes.h"
#include "neverd/lift/MIPS/MIPSRegs.h"
#include "neverd/loader/BinaryImage.h"
#include "neverd/loader/ELF/ELFIndexedData.h"
#include "neverd/loader/ELF/MIPSGPAnchor.h"
#include "neverd/loader/ReadOnlyBytes.h"
#include "neverd/support/BinaryEncoding.h"

#include "llvm/ADT/ArrayRef.h"
#include "llvm/ADT/DenseMap.h"
#include "llvm/ADT/DenseSet.h"
#include "llvm/ADT/STLExtras.h"
#include "llvm/ADT/SetVector.h"
#include "llvm/ADT/SmallVector.h"
#include "llvm/Support/MathExtras.h"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <iterator>
#include <optional>
#include <utility>

namespace neverd::mips {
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
  bool OnlyFrameWrites = false;
  // A separate o32 proof can keep a private GP spill across known calls.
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
  const bool LostBindings = Into.OnlyFrameWrites && !Other.OnlyFrameWrites;
  Into.OnlyFrameWrites &= Other.OnlyFrameWrites;
  if (Into.PrivateStores && !Other.PrivateStores) {
    Into.PrivateStores = false;
    Into.SavedGP.reset();
    return true;
  }
  if (Into.SavedGP && Into.SavedGP != Other.SavedGP) {
    Into.SavedGP.reset();
    return true;
  }
  return LostBindings || !Remove.empty();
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
    if (Var.Size != sizeof(uint32_t) && Var.Size != sizeof(uint64_t))
      return std::nullopt;
    const auto V = read(Var);
    if (!V || V->Base != Origin::Stack)
      return std::nullopt;
    const int64_t Offset = Var.Size == sizeof(uint32_t)
                               ? llvm::SignExtend64<32>(V->Bits)
                               : static_cast<int64_t>(V->Bits);
    if (Offset < -limits::ir::kSourceFrameAnalysisMaxFrame || Offset > 0)
      return std::nullopt;
    return Offset;
  }

  std::optional<int64_t> stackPointer() const {
    const auto It = State.GPRs.find(mipsreg::SP);
    if (It == State.GPRs.end())
      return std::nullopt;
    return stackOffset(NdVar::reg(mipsreg::SP, It->second.Size));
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
    // The callee may replace a writable binding. Its preserved registers
    // alone cannot re-establish a slot value loaded after the call.
    State.OnlyFrameWrites = false;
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
    if (!State.PrivateStores && !State.OnlyFrameWrites)
      return;
    const auto At =
        Op.NumInputs == 2 ? stackOffset(Op.Inputs[0]) : std::nullopt;
    const auto SP = stackPointer();
    if (!At || !SP || *At < *SP || !Op.Inputs[1].Size)
      return noteUnknownWrite();
    const int64_t End = *At + Op.Inputs[1].Size;
    if (End > 0)
      return noteUnknownWrite();
    if (!State.PrivateStores)
      return;
    constexpr int64_t Word = sizeof(uint32_t);
    if (State.SavedGP && *At < *State.SavedGP + Word && *State.SavedGP < End)
      State.SavedGP.reset();
    if (*At % Word || Op.Inputs[1].Size != Word)
      return;
    const auto Source = read(Op.Inputs[1]);
    if (Source && Source->Base == Origin::AdjustedEntry && Source->Bits == GP)
      State.SavedGP = At;
  }

  void noteUnknownWrite() {
    State.OnlyFrameWrites = false;
    abandonFrame();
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

using DataPageRead = std::pair<size_t, MIPSGOTPageBinding>;

struct BlockProof {
  llvm::SmallVector<DataPageRead, 0> DataReads;
  llvm::SmallVector<std::pair<size_t, uint64_t>, 4> Words;
  llvm::SmallVector<size_t, 1> Writes;
  llvm::SmallVector<std::pair<size_t, va_t>, 0> StaticSlotLoads;
  llvm::SmallVector<std::pair<size_t, va_t>, 0> StaticSlotCalls;
  size_t RequiredWords = 0;
  size_t UnmappedReads = 0;
  std::optional<std::pair<size_t, va_t>> PageRead;
  // Each edge records how many checks can execute before taking it.
  llvm::SmallVector<std::pair<int, size_t>, 2> Edges;
};

// Verify surviving aliases on every case edge. A register may hold the
// index before the page load and be dead at JR. A function-wide scan for
// reads would confuse those two lifetimes. Each block/register pair is
// visited at most once, even when dispatches share a successor or loop.
using VisitedUses = llvm::SmallDenseSet<std::pair<int, uint64_t>, 16>;

bool pageEscapes(const LowFunc &Function, const LowBlock &Dispatch,
                 uint64_t Reg, VisitedUses &Visited) {
  llvm::SmallVector<int, 8> Work(Dispatch.Succs.begin(), Dispatch.Succs.end());
  if (!Dispatch.ExceptionalSuccs.empty())
    return true;
  while (!Work.empty()) {
    const int Id = Work.pop_back_val();
    if (!Visited.insert({Id, Reg}).second)
      continue;
    const auto &Block = Function.Blocks[Id];
    if (!Block.ExceptionalSuccs.empty())
      return true;
    bool Killed = false;
    for (const auto &Op : Block.Ops) {
      if (Op.NumInputs > std::size(Op.Inputs))
        return true;
      for (unsigned I = 0; I < Op.NumInputs; ++I)
        if (Op.Inputs[I].isReg() && Op.Inputs[I].Offset == Reg)
          return true;
      // Do not treat a write in an annulled slot as unconditional, or
      // assume that an opaque call cannot observe the register.
      if (Op.Opcode == NdOp::CALL || Op.Opcode == NdOp::INDIR_CALL ||
          (Op.Opcode == NdOp::RETURN && Reg == mipsreg::V0) ||
          (Op.Opcode == NdOp::COND_BR && &Op != &Block.Ops.back()))
        return true;
      if (Op.Output.isReg() && Op.Output.Offset == Reg) {
        Killed = true;
        break;
      }
    }
    if (!Killed)
      llvm::append_range(Work, Block.Succs);
  }
  return false;
}

// A page cell can be shared by several address computations. Check all
// uses together, before either source view gives the word an initializer.
// Track only the low pointer bits: n32 widens them between word operations.
bool pageDataUsesFit(const LowFunc &Function, const LowBlock &Block,
                     llvm::ArrayRef<DataPageRead> Reads, Arch Target,
                     VisitedUses &Visited) {
  struct Range {
    uint64_t Low, High;
    bool Page;
    uint16_t Width = 0;
  };
  const auto &Storage = Reads.front().second;
  const auto Fits = [&](const Range &A, unsigned Bytes) {
    return Bytes && A.Low >= Storage.Base &&
           rangeInBounds(A.High - Storage.Base, Bytes, Storage.Size);
  };
  const unsigned W = Block.Ops[Reads.front().first].Output.Size;
  const uint64_t Mask = W == 4 ? UINT32_MAX : UINT64_MAX;
  llvm::SmallDenseMap<uint64_t, Range, 8> Regs, Temps;
  auto values = [&](const NdVar &V) -> auto & {
    return V.isReg() ? Regs : Temps;
  };
  va_t Insn = InvalidVA;
  for (size_t I = 0; I < Block.Ops.size(); ++I) {
    const auto &Op = Block.Ops[I];
    if (Insn != Op.Addr) {
      Insn = Op.Addr;
      Temps.clear();
    }
    if (Op.NumInputs > std::size(Op.Inputs) ||
        (Op.Opcode == NdOp::COND_BR && I + 1 != Block.Ops.size()) ||
        Op.Opcode == NdOp::CALL || Op.Opcode == NdOp::INDIR_CALL)
      return false;
    // SELECT has three inputs. Reject page operands in any other position.
    std::optional<Range> In[3];
    bool UsesPage = false;
    for (unsigned N = 0; N < Op.NumInputs; ++N) {
      const auto &V = Op.Inputs[N];
      if (V.isConst() && !isAddressProvenance(V.Provenance)) {
        if (N < std::size(In))
          In[N] = Range{V.Offset & Mask, V.Offset & Mask, false, V.Size};
        continue;
      }
      if (!V.isReg() && !V.isTemp())
        continue;
      auto &Map = values(V);
      const auto It = Map.find(V.Offset);
      if (It == Map.end())
        continue;
      if (N >= std::size(In) || It->second.Width != V.Size) {
        if (It->second.Page)
          return false;
        continue;
      }
      In[N] = It->second;
      UsesPage |= It->second.Page;
    }
    if (Op.Opcode == NdOp::RETURN) {
      const auto V = Regs.find(mipsreg::V0);
      if (V != Regs.end() && V->second.Page && !Fits(V->second, 1))
        return false;
    }
    const auto &Out = Op.Output;
    if (Out.isReg() || Out.isTemp())
      values(Out).erase(Out.Offset);
    const auto &[A, B, C] = In;
    std::optional<Range> Result;
    if (!Reads.empty() && I == Reads.front().first) {
      const auto &Page = Reads.front().second;
      if (UsesPage || Page.Base != Storage.Base ||
          Page.Addend != Storage.Addend || Out.Size != W)
        return false;
      const va_t Bits = Page.Base + Page.Addend;
      Result = Range{Bits, Bits, true};
      Reads = Reads.drop_front();
    } else if (UsesPage && Op.Opcode == NdOp::INTRINSIC && B && B->Page &&
               (isDefaultAddressAlignmentGuard(Op) ||
                (mipsScalarLowShapeIsValid(Op, Target) &&
                 Op.Inputs[0].Offset ==
                     unsigned(Intrinsic::MIPSRequireWord)))) {
      continue;
    } else if (UsesPage && A && A->Page &&
               (Op.Opcode == NdOp::LOAD || Op.Opcode == NdOp::STORE)) {
      const bool Store = Op.Opcode == NdOp::STORE;
      if (Op.NumInputs != (Store ? 2 : 1) || (B && B->Page) ||
          Op.MemoryAddressSpace != NdMemoryAddressSpace::Default ||
          Op.MemoryOrdering != NdMemoryOrdering::None ||
          !Fits(*A, Store ? Op.Inputs[1].Size : Out.Size))
        return false;
      continue;
    } else if (A && A->Width >= W &&
               ((Op.NumInputs == 1 &&
                 (Op.Opcode == NdOp::COPY || Op.Opcode == NdOp::INT_ZEXT ||
                  Op.Opcode == NdOp::INT_SEXT)) ||
                (Op.Opcode == NdOp::SUBBYTES && Op.NumInputs == 2 &&
                 Op.Inputs[1].isConst() && !Op.Inputs[1].Offset))) {
      Result = A;
    } else if (Op.Opcode == NdOp::INT_ADD && Op.NumInputs == 2 && A && B &&
               A->Width >= W && B->Width >= W && !(A->Page && B->Page)) {
      uint64_t Low = (A->Low + B->Low) & Mask;
      const auto Span = A->High - A->Low;
      if (Span <= Mask - Low && B->High - B->Low <= Mask - Low - Span)
        Result = Range{Low, Low + Span + (B->High - B->Low), UsesPage};
    } else if (Op.Opcode == NdOp::SELECT && Op.NumInputs == 3 && B && C &&
               (!A || !A->Page) && B->Page && C->Page) {
      Result =
          Range{std::min(B->Low, C->Low), std::max(B->High, C->High), true};
    } else if (!UsesPage && Op.NumInputs == 2 && B && B->Low == B->High) {
      if (Op.Opcode == NdOp::INT_AND)
        Result = Range{0, B->High, false};
      else if (Op.Opcode == NdOp::INT_LEFT && A && B->Low < W * kBitsPerByte &&
               A->High <= (Mask >> B->Low))
        Result = Range{A->Low << B->Low, A->High << B->Low, false};
    }
    if (Result && Out.Size >= W && (Out.isReg() || Out.isTemp())) {
      Result->Width = Out.Size;
      values(Out)[Out.Offset] = *Result;
    } else if (UsesPage)
      return false;
  }
  return Reads.empty() && llvm::none_of(Regs, [&](const auto &Reg) {
           if (!Reg.second.Page)
             return false;
           // A second result could otherwise carry a raw data page across a
           // return without an explicit LowIR operand.
           if (Reg.first == mipsreg::V1 && !Fits(Reg.second, 1))
             return true;
           return pageEscapes(Function, Block, Reg.first, Visited);
         });
}

// The rounded page need not name a mapped object. Its only consumer must
// be the indexed address of this particular authenticated table read.
bool feedsTable(const LowBlock &Block, size_t Index, va_t Page,
                const JumpTable &Table, const LowFunc &Function, Arch Target,
                VisitedUses &Visited) {
  struct Address {
    uint64_t Base;
    uint16_t Width;
    bool Indexed;
  };
  llvm::SmallDenseMap<uint64_t, Address, 4> Regs, Temps;
  auto values = [&](const NdVar &V) -> auto & {
    return V.isReg() ? Regs : Temps;
  };
  const auto &Load = Block.Ops[Index];
  const auto W = Load.Output.Size;
  values(Load.Output)[Load.Output.Offset] = {Page, W, false};
  bool Matched = false;
  va_t Insn = Load.Addr;
  for (size_t I = Index + 1; I < Block.Ops.size(); ++I) {
    const auto &Op = Block.Ops[I];
    if (Insn != Op.Addr) {
      Temps.clear();
      Insn = Op.Addr;
    }
    if (Op.NumInputs > std::size(Op.Inputs))
      return false;
    std::optional<Address> A;
    unsigned At = 0;
    for (unsigned N = 0; N < Op.NumInputs; ++N) {
      const auto &V = Op.Inputs[N];
      if (!V.isReg() && !V.isTemp())
        continue;
      auto &Map = values(V);
      const auto It = Map.find(V.Offset);
      if (It == Map.end())
        continue;
      if (A || It->second.Width != V.Size)
        return false;
      A = It->second;
      At = N;
    }
    const NdVar &Out = Op.Output;
    if (Out.isReg() || Out.isTemp())
      values(Out).erase(Out.Offset);
    if (!A)
      continue;
    if (Matched)
      return false;
    if (Op.Opcode == NdOp::INTRINSIC)
      if (At == 1 &&
          ((isDefaultAddressAlignmentGuard(Op) && Op.NumInputs == 3 &&
            Op.Inputs[2].Offset == W && A->Indexed &&
            A->Base == Table.BaseAddr) ||
           (mipsScalarLowShapeIsValid(Op, Target) &&
            Op.Inputs[0].Offset == unsigned(Intrinsic::MIPSRequireWord))))
        continue;
    if (Op.Opcode == NdOp::LOAD && Op.NumInputs == 1 && A->Indexed &&
        A->Base == Table.BaseAddr && Out.Size == W &&
        Op.MemoryOrdering == NdMemoryOrdering::None &&
        Op.MemoryAddressSpace == NdMemoryAddressSpace::Default &&
        Table.AuthenticatedTableLoads.front() ==
            JumpTableOpOccurrence{Op.Addr, Op.Seq, Out.Size}) {
      Matched = true;
      continue;
    }
    if (!Out.isReg() && !Out.isTemp())
      return false;
    if (Op.Opcode == NdOp::INT_ADD && Op.NumInputs == 2 &&
        A->Width == Out.Size && Op.Inputs[1 - At].Size == Out.Size) {
      const auto &Other = Op.Inputs[1 - At];
      if (Other.isConst() && !isAddressProvenance(Other.Provenance)) {
        A->Base += Other.Offset;
        if (W == sizeof(uint32_t))
          A->Base = uint32_t(A->Base);
      } else if (!A->Indexed && (Other.isReg() || Other.isTemp())) {
        A->Indexed = true;
      } else {
        return false;
      }
    } else if (!(Op.Opcode == NdOp::COPY && Op.NumInputs == 1 &&
                 A->Width == Out.Size) &&
               !(W == 4 && Op.NumInputs == 1 && A->Width == 4 &&
                 Out.Size == 8 &&
                 (Op.Opcode == NdOp::INT_SEXT ||
                  Op.Opcode == NdOp::INT_ZEXT)) &&
               !(W == 4 && Op.Opcode == NdOp::SUBBYTES && Op.NumInputs == 2 &&
                 At == 0 && A->Width == 8 && Out.Size == 4 &&
                 Op.Inputs[1].isConst() && !Op.Inputs[1].Offset))
      return false;
    A->Width = Out.Size;
    values(Out)[Out.Offset] = *A;
  }
  return Matched && llvm::none_of(Regs, [&](const auto &V) {
           return pageEscapes(Function, Block, V.first, Visited);
         });
}

struct SkippedSlot {
  va_t Resume, Taken;
  EntryState Before;
  size_t Words;
};

/// The final register state follows the executed slot. A guarded unit also
/// publishes the state just before its slot for the annulled edge.
bool scanPrefix(const LowBlock &Block, const BinaryImage &Image, uint64_t GP,
                EntryValues &Values, BlockProof &Proof,
                std::optional<SkippedSlot> &Skipped,
                llvm::function_ref<bool(va_t, bool)> StaticSlot,
                llvm::function_ref<bool(va_t)> PreservesFrame) {
  const Arch Target = Image.Arch;
  const auto &UnmappedGOTPageSlots = Image.MIPS->UnmappedGOTPageSlots;
  const uint16_t GPRBytes = isMIPS64(Target) ? 8 : 4;
  const bool SignedWordPointers = hasMIPS32BitAddressIn64BitGPR(Target);
  const bool Dispatch =
      !Block.Ops.empty() && Block.Ops.back().Opcode == NdOp::INDIR_BR;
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
        Values.noteUnknownWrite();
      else if (Op.Opcode == NdOp::STORE)
        Values.store(Op, GP);
      if (!Op.Output.isReg() && !Op.Output.isTemp())
        continue;
      std::optional<va_t> Slot;
      if ((StaticSlot || Dispatch) && Op.Opcode == NdOp::LOAD &&
          Op.NumInputs == 1 && Op.MemoryOrdering == NdMemoryOrdering::None &&
          Op.MemoryAddressSpace == NdMemoryAddressSpace::Default)
        if (const auto Key = Values.linkedSlot(Op.Inputs[0], Op.Output.Size);
            Key) {
          if (Dispatch)
            Proof.PageRead.emplace(I, *Key);
          if (StaticSlot && StaticSlot(*Key, Values.state().OnlyFrameWrites)) {
            Slot = *Key;
            Proof.StaticSlotLoads.emplace_back(I, *Key);
          }
        }
      if (Op.Opcode == NdOp::LOAD && !UnmappedGOTPageSlots.empty() &&
          Values.readsGOTPage(Op.Inputs[0], Op.Output.Size,
                              UnmappedGOTPageSlots)) {
        const auto Key = Values.linkedSlot(Op.Inputs[0], Op.Output.Size);
        const auto Page =
            Key && Op.NumInputs == 1 &&
                    Op.MemoryOrdering == NdMemoryOrdering::None &&
                    Op.MemoryAddressSpace == NdMemoryAddressSpace::Default
                ? mipsGOTPageBinding(Image, *Key)
                : std::nullopt;
        if (Page)
          Proof.DataReads.emplace_back(I, *Page);
        else
          ++Proof.UnmappedReads;
      }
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

} // namespace

PICStatus
analyzePICGlobalPointer(const LowFunc &Function, const BinaryImage &Image,
                        llvm::function_ref<bool(va_t, bool)> StaticSlot,
                        llvm::function_ref<bool(va_t)> PreservesFrame,
                        llvm::function_ref<void(int, size_t, va_t)> RecordCall,
                        std::optional<LowFunc> *Projection) {
  if (Projection)
    Projection->reset();
  if (!isMIPS(Image.Arch) || !Image.MIPS || !Image.MIPS->PICGP ||
      Function.Blocks.empty())
    return PICStatus::OK;
  // This proof uses block IDs as indices, including when reporting calls.
  for (size_t I = 0; I < Function.Blocks.size(); ++I) {
    const auto &B = Function.Blocks[I];
    if (B.Id < 0 || size_t(B.Id) != I ||
        llvm::any_of(
            B.Succs,
            [&](int Succ) {
              return Succ < 0 || size_t(Succ) >= Function.Blocks.size();
            }))
      return PICStatus::OK;
  }
  const LowBlock &Entry = Function.Blocks.front();
  if (Entry.StartAddr != Function.Entry || !Entry.ExceptionalPreds.empty())
    return PICStatus::OK;
  const auto Mode = Image.instructionModeAt(Function.Entry);
  if (!Mode || *Mode == InstructionMode::MIPS16)
    return PICStatus::OK;

  struct Input {
    EntryState Incoming;
    llvm::SmallVector<int, 2> Predecessors;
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
  if (Complete && StaticSlot) {
    Inputs[0].Incoming.OnlyFrameWrites = true;
    Inputs[0].Incoming.PrivateStores =
        PreservesFrame && isMIPSO32(Image.Arch) && !isMIPS64(Image.Arch);
    Inputs[0].Incoming.GPRs[mipsreg::SP] = {0, Origin::Stack, false, GPRBytes};
  }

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
    const bool Full = scanPrefix(Block, Image, GP, Values, Proof, Skipped,
                                 StaticSlot, PreservesFrame);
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

  // Match the final edges. A loop may initially carry an entry-relative
  // register through a call, then lose it when the back edge arrives.
  // Its earlier continuation must no longer justify a successor.
  for (const auto &[Id, State] : Inputs)
    for (const auto &[Succ, Words] : State.Proof.Edges)
      Inputs.find(Succ)->second.Predecessors.push_back(Id);

  // An opaque predecessor (for example a separate entry) can
  // arrive with every entry-derived register clobbered. No descendant can
  // reconstruct entry provenance from a scalar alone.
  for (auto &[Id, State] : Inputs) {
    const auto &Declared = Function.Blocks[Id].Preds;
    auto &Actual = State.Predecessors;
    if (Actual.size() != Declared.size()) {
      Ready.insert(Id);
      continue;
    }
    if (llvm::equal(Actual, Declared))
      continue;
    auto Sorted = Declared;
    llvm::sort(Sorted);
    llvm::sort(Actual);
    if (!llvm::equal(Actual, Sorted))
      Ready.insert(Id);
  }
  while (!Ready.empty()) {
    auto At = Inputs.find(Ready.pop_back_val());
    if (At == Inputs.end())
      continue;
    for (const auto &[Succ, Words] : At->second.Proof.Edges)
      Ready.insert(Succ);
    Inputs.erase(At);
  }

  struct PageRead {
    int Id;
    size_t Index;
    va_t Page, Base, Owner;
  };
  llvm::SmallVector<PageRead, 0> Pages;
  llvm::SmallDenseMap<va_t, const JumpTable *, 2> Tables;
  const unsigned W = Image.getPointerSize();
  if (Projection && Complete)
    for (const auto &T : Function.JumpTables) {
      auto [It, Inserted] = Tables.try_emplace(T.InsnAddr, &T);
      if (!Inserted || !T.HasBaseAddr || !T.HasTargetBase || !T.IsRelative ||
          !T.IsSigned || !T.IndexDomainAuthenticated || T.MutatedUnsafe ||
          T.AnalysisOnly || T.AuthenticatedTableLoads.size() != 1 ||
          T.EntrySize != W ||
          T.TargetBase != mipsRegisterCodeAddress(Image.Arch, GP))
        It->second = nullptr;
    }
  VisitedUses Visited;
  std::optional<ELFIndexedData> Layout;
  auto recoverPage = [&](int Id, const BlockProof &Proof) {
    const auto &Block = Function.Blocks[Id];
    if (!Proof.PageRead || Tables.empty() || Block.Ops.empty() ||
        Block.Ops.back().Opcode != NdOp::INDIR_BR)
      return false;
    const auto *Table = Tables.lookup(Block.Ops.back().Addr);
    if (!Table)
      return false;
    const auto [Index, Slot] = *Proof.PageRead;
    const auto Page = readImmutableMIPSGOTPage(Image, Slot);
    if (!Page || !llvm::isInt<16>(int64_t(Table->BaseAddr - *Page)))
      return false;
    if (!Layout)
      Layout.emplace(Image);
    const auto Owner = Layout->readOnlyOwner(Table->BaseAddr, W);
    if (!Owner)
      return false;
    if (Proof.UnmappedReads) {
      const auto &Slots = Image.MIPS->UnmappedGOTPageSlots;
      if (Proof.UnmappedReads != 1 ||
          !std::binary_search(Slots.begin(), Slots.end(), Slot))
        return false;
      if (!feedsTable(Block, Index, *Page, *Table, Function, Image.Arch,
                      Visited))
        return false;
      Pages.push_back({Id, Index, *Page, Table->BaseAddr, *Owner});
    } else {
      auto It = Image.DataPtrRelocTargetOwners.find(Slot);
      if (It == Image.DataPtrRelocTargetOwners.end() || It->second != *Owner)
        return false;
      Pages.push_back({Id, Index, *Page, *Page, *Owner});
    }
    return true;
  };
  for (const auto &[Id, State] : Inputs) {
    if (!State.Proof.DataReads.empty() &&
        !pageDataUsesFit(Function, Function.Blocks[Id], State.Proof.DataReads,
                         Image.Arch, Visited))
      return PICStatus::UnmappedGOTPage;
    if (!recoverPage(Id, State.Proof) && State.Proof.UnmappedReads)
      return PICStatus::UnmappedGOTPage;
    if (!State.Proof.Writes.empty())
      Ready.insert(Id);
  }
  if (Ready.empty() && Pages.empty())
    return PICStatus::OK;

  if (!Ready.empty() && Complete && RecordCall)
    for (const auto &[Id, State] : Inputs)
      for (const auto &[Index, Slot] : State.Proof.StaticSlotCalls)
        RecordCall(Function.Blocks[Id].Id, Index, Slot);
  if (!Projection)
    return PICStatus::OK;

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

  LowFunc &Projected = Projection->emplace(Function);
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
  for (const auto &[Id, Index, Page, Base, Owner] : Pages) {
    // The table can start partway through its section. Keep the actual
    // section identity separate from both the table and its rounded page.
    auto &Op = Projected.Blocks[Id].Ops[Index];
    Op.Inputs[0] = NdVar::dataAddress(Base, W, Owner);
    if (Page == Base) {
      Op.Opcode = NdOp::COPY;
    } else {
      Op.Opcode = NdOp::INT_ADD;
      Op.NumInputs = 2;
      Op.Inputs[1] = NdVar::scalar(Page - Base, W);
    }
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
    }
  return PICStatus::OK;
}

} // namespace neverd::mips
