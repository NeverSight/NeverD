//===- PipelineUnsetRecordFields.cpp - Record halves no caller reads ------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// A function returning an integer pair whose high half some returns leave
/// as the function was entered, where no parameter arrives, computes nothing
/// there: Rust returns `Option<&[u8]>`'s `None` as a zero pointer and
/// whatever RDX held.  Where those returns give the low half one constant,
/// the function's address reaches nothing but direct calls the run converted,
/// and each call reads the high half only past a test that finds the low half
/// other than that constant, no caller reads what those returns leave, and
/// they may return any value there (MedFunc::UnsetRecordFieldsUnread).
///
//===----------------------------------------------------------------------===//

#include "PipelineReturnModelingDetail.h"
#include "X86/X64DirectBranchSites.h"

#include "neverd/ArchSupport.h"
#include "neverd/ir/TargetRegInfo.h"
#include "neverd/ir/low/LowIR.h"
#include "neverd/ir/med/MedCallLeftovers.h"
#include "neverd/ir/med/MedIR.h"
#include "neverd/ir/med/MedPrologueSaves.h"
#include "neverd/loader/BinaryImage.h"
#include "neverd/pipeline/Pipeline.h"
#include "neverd/support/BinaryEncoding.h"
#include "neverd/support/ISAEncoding.h"

#include "llvm/ADT/STLExtras.h"
#include "llvm/ADT/SmallVector.h"

#include <algorithm>
#include <cstdint>
#include <map>
#include <optional>
#include <set>
#include <tuple>
#include <utility>
#include <vector>

namespace neverd {
namespace {

using ValueKey = std::tuple<int, int, int>;

ValueKey keyOf(const MedVar &V) { return {V.Kind, V.Id, V.SSAVer}; }

/// The values holding bits of a pair's low half, by the mask of the bits
/// each holds.
using LowBits = std::map<ValueKey, uint64_t>;

/// The bits of a value \p Bytes wide.
uint64_t bytesMask(unsigned Bytes) {
  return Bytes >= 8 ? ~uint64_t(0) : (uint64_t(1) << (8 * Bytes)) - 1;
}

/// The operation defining each value of a function.
class Definitions {
public:
  explicit Definitions(const MedFunc &Func) {
    for (const MedBlock &Block : Func.Blocks)
      for (const MedOp &Op : Block.Ops)
        if (Op.Output.Size && !Op.Output.isConst())
          Defs.try_emplace(keyOf(Op.Output), &Op);
  }

  const MedOp *of(const MedVar &V) const {
    if (V.isConst())
      return nullptr;
    const auto Found = Defs.find(keyOf(V));
    return Found == Defs.end() ? nullptr : Found->second;
  }

private:
  std::map<ValueKey, const MedOp *> Defs;
};

/// The constant \p V holds, past copies and widening (`xor eax, eax`).
std::optional<uint64_t> constantOf(const Definitions &Defs, MedVar V) {
  for (unsigned Depth = 0; Depth < 8; ++Depth) {
    if (V.isConst())
      return V.ConstVal;
    const MedOp *Def = Defs.of(V);
    if (!Def)
      return std::nullopt;
    if ((Def->Opcode == NdOp::COPY || Def->Opcode == NdOp::INT_ZEXT) &&
        Def->NumInputs == 1) {
      V = Def->Inputs[0];
      continue;
    }
    if ((Def->Opcode == NdOp::INT_XOR || Def->Opcode == NdOp::INT_SUB) &&
        Def->NumInputs == 2 && !Def->Inputs[0].isConst() &&
        keyOf(Def->Inputs[0]) == keyOf(Def->Inputs[1]))
      return 0;
    return std::nullopt;
  }
  return std::nullopt;
}

/// Whether the values the high register holds that nothing computed for it
/// (unknownValuesOf) reach nothing but copies, views and joins of them, and
/// returns.
bool unknownHighOnlyReturned(const MedFunc &Func, uint64_t High,
                             uint16_t Word) {
  std::set<ValueKey> Carried;
  for (const MedVar &Value : unknownValuesOf(Func, High, Word))
    Carried.insert(keyOf(Value));
  // Rounds over the function until no copy or join of them is new.
  for (bool Changed = !Carried.empty(); Changed;) {
    Changed = false;
    for (const MedBlock &Block : Func.Blocks) {
      for (const PhiNode &Phi : Block.Phis)
        if (llvm::any_of(Phi.Args, [&](const std::pair<int, MedVar> &Arg) {
              return Carried.count(keyOf(Arg.second)) != 0;
            }))
          Changed |= Carried.insert(keyOf(Phi.Output)).second;
      for (const MedOp &Op : Block.Ops)
        for (uint8_t I = 0; I < Op.NumInputs; ++I) {
          if (Op.Opcode == NdOp::RETURN || !Carried.count(keyOf(Op.Inputs[I])))
            continue;
          if ((Op.Opcode != NdOp::COPY || Op.NumInputs != 1) &&
              (Op.Opcode != NdOp::SUBBYTES || I != 0 || Op.NumInputs != 2 ||
               !Op.Inputs[1].isConst()))
            return false;
          if (Op.Output.Size && !Op.Output.isConst())
            Changed |= Carried.insert(keyOf(Op.Output)).second;
        }
    }
  }
  return true;
}

} // namespace

/// The code addresses the run refers to otherwise than by a direct call that
/// returns to its caller: an operation's constant (a function MedIR left out
/// counts every one of its own), a relocated pointer, an export another
/// module binds to (not Export::StaticOnly) or the entry.
/// A constant code slot (BinaryImage::ConstantCodeSlots) refers to its
/// function only where an operation names the slot itself: calls through it
/// are direct calls.  An image that runs at its link-time addresses holds
/// pointers to code without relocations (BinaryImage::LoadsAtLinkAddress), so
/// there every aligned word of its bytes equal to one of \p Candidates refers
/// to it too; elsewhere such a word is no pointer without its relocation (the
/// addend of a slot's own, in the relocation table, among them).
std::set<va_t> referencedOutsideDirectCalls(const BinaryImage &Img,
                                            const PipelineResult &Result,
                                            const std::set<va_t> &Candidates) {
  std::set<va_t> Named, Converted;
  for (const MedFunc &Func : Result.MedFuncs) {
    Converted.insert(Func.Entry);
    for (const MedBlock &Block : Func.Blocks)
      for (const MedOp &Op : Block.Ops)
        for (uint8_t I = 0; I < Op.NumInputs; ++I)
          if (Op.Inputs[I].isConst() &&
              !(I == 0 && Op.Opcode == NdOp::CALL && !Op.IsTailCall))
            Named.insert(Op.Inputs[I].ConstVal);
  }
  for (const LowFunc &Func : Result.LowFuncs)
    if (!Converted.count(Func.Entry))
      for (const LowBlock &Block : Func.Blocks)
        for (const LowOp &Op : Block.Ops)
          for (uint8_t I = 0; I < Op.NumInputs; ++I)
            if (Op.Inputs[I].isConst())
              Named.insert(Op.Inputs[I].Offset);
  std::set<va_t> Referenced = Named;
  const unsigned Width = Img.getPointerSize();
  for (const uint64_t Slot : Img.CodePtrRelocSlots) {
    if (Img.ConstantCodeSlots.count(Slot) && !Named.count(Slot))
      continue;
    if (const uint8_t *Bytes = Img.readVA(Slot, Width))
      Referenced.insert(normalizeCodeAddress(
          static_cast<va_t>(
              readPtr(Bytes, Width == 8, archLittleEndian(Img.Arch))),
          Img.Arch, Img.Mode));
  }
  for (const Export &Exp : Img.Exports)
    if (!Exp.StaticOnly)
      Referenced.insert(normalizeCodeAddress(Exp.Addr, Img.Arch, Img.Mode));
  if (Img.Entry)
    Referenced.insert(normalizeCodeAddress(Img.Entry, Img.Arch, Img.Mode));
  if (Candidates.empty() || !Img.LoadsAtLinkAddress)
    return Referenced;
  const bool Wide = Width == 8, Little = archLittleEndian(Img.Arch);
  const va_t Lowest = *Candidates.begin(), Highest = *Candidates.rbegin();
  for (const Segment &Seg : Img.Segments)
    for (size_t I = (Width - Seg.VA % Width) % Width;
         I + Width <= Seg.Data.size(); I += Width) {
      const va_t Value = normalizeCodeAddress(
          static_cast<va_t>(readPtr(&Seg.Data[I], Wide, Little)), Img.Arch,
          Img.Mode);
      if (Value < Lowest || Value > Highest || !Candidates.count(Value))
        continue;
      // The linker's own copy of what a constant code slot's relocation
      // writes: calls through the slot are direct calls.
      const va_t Slot = Seg.VA + I;
      if (Img.ConstantCodeSlots.count(Slot) && !Named.count(Slot))
        continue;
      Referenced.insert(Value);
    }
  return Referenced;
}

namespace {

/// What a caller's branches prove on entry to its blocks.
class BranchFacts {
public:
  explicit BranchFacts(const MedFunc &Func) : Func(Func), Defs(Func) {
    Valid = buildDominators();
    if (!Valid)
      return;
    // A block one conditional branch alone enters knows which way it went.
    for (size_t I = 0; I < Func.Blocks.size(); ++I) {
      const MedBlock &Block = Func.Blocks[I];
      if (Block.Ops.empty() || Order[I] < 0)
        continue;
      const MedOp &Branch = Block.Ops.back();
      if (Branch.Opcode != NdOp::COND_BR || Branch.NumInputs != 2 ||
          !Branch.Inputs[0].isConst() || Branch.Inputs[1].isConst() ||
          Block.Succs.size() != 2 || Block.Succs[0] == Block.Succs[1])
        continue;
      for (int Succ : Block.Succs) {
        const auto Found = IndexOfId.find(Succ);
        if (Found == IndexOfId.end())
          continue;
        const MedBlock &Next = Func.Blocks[Found->second];
        if (Next.Preds.size() != 1 || !Next.ExceptionalPreds.empty())
          continue;
        const bool Taken = Next.StartAddr == Branch.Inputs[0].ConstVal;
        Entry[Found->second] = {Branch.Inputs[1], Taken};
      }
    }
  }

  /// Whether every path to \p Block passes an edge where a value of
  /// \p Lows (the low half and its copies) differs from \p Constant.
  bool differs(int BlockId, const LowBits &Lows, uint64_t Constant) const {
    if (!Valid)
      return false;
    const auto Found = IndexOfId.find(BlockId);
    if (Found == IndexOfId.end() || Order[Found->second] < 0)
      return false;
    for (int Up = static_cast<int>(Found->second);;) {
      if (const auto Fact = Entry.find(static_cast<size_t>(Up));
          Fact != Entry.end() &&
          provesDifferent(Fact->second.first, Fact->second.second, Lows,
                          Constant))
        return true;
      if (Idom[Up] == Up || Idom[Up] < 0)
        return false;
      Up = Idom[Up];
    }
  }

  /// Whether the edge from block \p From to block \p To passes only where a
  /// value of \p Lows differs from \p Constant: \p From lies past such an
  /// edge, or its own branch takes this edge only then.
  bool edgeDiffers(int From, int To, const LowBits &Lows,
                   uint64_t Constant) const {
    if (differs(From, Lows, Constant))
      return true;
    const MedBlock *Source = block(From), *Target = block(To);
    if (!Valid || !Source || !Target || Source->Ops.empty() ||
        Source->Succs.size() != 2 || Source->Succs[0] == Source->Succs[1])
      return false;
    const MedOp &Branch = Source->Ops.back();
    return Branch.Opcode == NdOp::COND_BR && Branch.NumInputs == 2 &&
           Branch.Inputs[0].isConst() && !Branch.Inputs[1].isConst() &&
           provesDifferent(Branch.Inputs[1],
                           Target->StartAddr == Branch.Inputs[0].ConstVal, Lows,
                           Constant);
  }

  /// The block \p Id names, or null.
  const MedBlock *block(int Id) const {
    const auto Found = IndexOfId.find(Id);
    return Found == IndexOfId.end() ? nullptr : &Func.Blocks[Found->second];
  }

private:
  const MedFunc &Func;
  Definitions Defs;
  bool Valid = false;
  std::map<int, size_t> IndexOfId;
  std::vector<int> Order, Idom;
  std::map<size_t, std::pair<MedVar, bool>> Entry;

  /// The mask of the low half's bits \p V holds, as it holds them, past
  /// copies, widening, `test x, x`, its low bytes and an AND with a constant
  /// (`test al, 1`).
  std::optional<uint64_t> lowBits(MedVar V, const LowBits &Lows) const {
    uint64_t Mask = ~uint64_t(0);
    for (unsigned Depth = 0; Depth < 8 && !V.isConst(); ++Depth) {
      if (const auto Found = Lows.find(keyOf(V)); Found != Lows.end())
        return Mask & Found->second;
      const MedOp *Def = Defs.of(V);
      if (!Def || !Def->NumInputs)
        return std::nullopt;
      if ((Def->Opcode == NdOp::COPY || Def->Opcode == NdOp::INT_ZEXT) &&
          Def->NumInputs == 1) {
        V = Def->Inputs[0];
        continue;
      }
      if ((Def->Opcode == NdOp::INT_AND || Def->Opcode == NdOp::INT_OR) &&
          Def->NumInputs == 2 && !Def->Inputs[0].isConst() &&
          keyOf(Def->Inputs[0]) == keyOf(Def->Inputs[1])) {
        V = Def->Inputs[0];
        continue;
      }
      if (Def->Opcode == NdOp::INT_AND && Def->NumInputs == 2 &&
          Def->Inputs[0].isConst() != Def->Inputs[1].isConst()) {
        const bool First = Def->Inputs[0].isConst();
        Mask &= Def->Inputs[First ? 0 : 1].ConstVal;
        V = Def->Inputs[First ? 1 : 0];
        continue;
      }
      if (Def->Opcode == NdOp::SUBBYTES && Def->NumInputs == 2 &&
          Def->Inputs[1].isConst() && Def->Inputs[1].ConstVal == 0) {
        Mask &= bytesMask(Def->Output.Size);
        V = Def->Inputs[0];
        continue;
      }
      return std::nullopt;
    }
    return std::nullopt;
  }

  /// Whether condition \p Cond holding \p Holds proves a low value other
  /// than \p Constant.
  bool provesDifferent(MedVar Cond, bool Holds, const LowBits &Lows,
                       uint64_t Constant) const {
    for (unsigned Depth = 0; Depth < 8 && !Cond.isConst(); ++Depth) {
      const MedOp *Def = Defs.of(Cond);
      if (!Def || !Def->NumInputs)
        return false;
      if (Def->Opcode == NdOp::BOOL_NOT && Def->NumInputs == 1) {
        Holds = !Holds;
        Cond = Def->Inputs[0];
        continue;
      }
      if (Def->Opcode == NdOp::COPY && Def->NumInputs == 1) {
        Cond = Def->Inputs[0];
        continue;
      }
      if ((Def->Opcode != NdOp::INT_EQUAL &&
           Def->Opcode != NdOp::INT_NOTEQUAL) ||
          Def->NumInputs != 2)
        return false;
      const MedVar &A = Def->Inputs[0], &B = Def->Inputs[1];
      const MedVar *Other = A.isConst() ? &B : B.isConst() ? &A : nullptr;
      const MedVar *Value = A.isConst() ? &A : &B;
      if (!Other || Other->isConst())
        return false;
      const std::optional<uint64_t> Mask = lowBits(*Other, Lows);
      if (!Mask)
        return false;
      // The bits compared, as wide as the comparison, against the constant's.
      const uint64_t Compared = Value->ConstVal & bytesMask(Other->Size);
      const uint64_t Expected = Constant & *Mask;
      const bool Equal = (Def->Opcode == NdOp::INT_EQUAL) == Holds;
      return Equal ? Compared != Expected : Compared == Expected;
    }
    return false;
  }

  bool buildDominators() {
    const size_t N = Func.Blocks.size();
    if (!N)
      return false;
    for (size_t I = 0; I < N; ++I)
      if (!IndexOfId.try_emplace(Func.Blocks[I].Id, I).second)
        return false;
    const auto Successors = [&](size_t I) {
      llvm::SmallVector<size_t, 4> Result;
      const MedBlock &Block = Func.Blocks[I];
      for (int Id : Block.Succs)
        if (const auto Found = IndexOfId.find(Id); Found != IndexOfId.end())
          Result.push_back(Found->second);
      for (const ExceptionalEdge &Edge : Block.ExceptionalSuccs)
        if (const auto Found = IndexOfId.find(Edge.BlockId);
            Found != IndexOfId.end())
          Result.push_back(Found->second);
      return Result;
    };
    Order.assign(N, -1);
    std::vector<size_t> PostOrder;
    std::vector<char> Seen(N, 0);
    std::vector<std::pair<size_t, llvm::SmallVector<size_t, 4>>> Stack;
    Seen[0] = 1;
    Stack.emplace_back(0, Successors(0));
    while (!Stack.empty()) {
      auto &[Block, Next] = Stack.back();
      if (Next.empty()) {
        PostOrder.push_back(Block);
        Stack.pop_back();
        continue;
      }
      const size_t Succ = Next.back();
      Next.pop_back();
      if (!Seen[Succ]) {
        Seen[Succ] = 1;
        Stack.emplace_back(Succ, Successors(Succ));
      }
    }
    std::vector<size_t> Rpo(PostOrder.rbegin(), PostOrder.rend());
    for (size_t I = 0; I < Rpo.size(); ++I)
      Order[Rpo[I]] = static_cast<int>(I);
    std::vector<llvm::SmallVector<size_t, 4>> Predecessors(N);
    for (size_t I : Rpo)
      for (size_t Succ : Successors(I))
        Predecessors[Succ].push_back(I);
    Idom.assign(N, -1);
    Idom[0] = 0;
    const auto Intersect = [&](int A, int B) {
      while (A != B) {
        while (Order[A] > Order[B])
          A = Idom[A];
        while (Order[B] > Order[A])
          B = Idom[B];
      }
      return A;
    };
    for (bool Changed = true; Changed;) {
      Changed = false;
      for (size_t I : llvm::drop_begin(Rpo)) {
        int New = -1;
        for (size_t Pred : Predecessors[I]) {
          if (Idom[Pred] < 0)
            continue;
          New = New < 0 ? static_cast<int>(Pred)
                        : Intersect(static_cast<int>(Pred), New);
        }
        if (New >= 0 && Idom[I] != New) {
          Idom[I] = New;
          Changed = true;
        }
      }
    }
    return true;
  }
};

/// Whether every path to op \p Before of \p Block that leaves the high
/// register what nothing computed for it gives \p Low, the low half there,
/// one constant: the constant each PHI of the low half takes from the edge
/// the path enters by, joined into \p Constant.  Such a path reaches a call
/// that leaves a clobber there (\p ClobberingCalls), or the entry where no
/// parameter arrives in the register (\p EntryUnknown), before any write of
/// it.  A path an exceptional edge enters answers false.
bool unsetPathsGiveConstant(const MedFunc &Func, const Definitions &Defs,
                            const BranchFacts &Facts, const MedBlock &Block,
                            size_t Before, const MedVar &Low, uint64_t High,
                            uint16_t Word, const TargetRegInfo &TRI,
                            BinaryFormat Format,
                            const std::set<uint32_t> &ClobberingCalls,
                            bool EntryUnknown,
                            std::optional<uint64_t> &Constant) {
  const auto Gives = [&](const MedVar &Value) {
    const std::optional<uint64_t> Given = constantOf(Defs, Value);
    if (!Given || (Constant && *Constant != *Given))
      return false;
    Constant = Given;
    return true;
  };
  // A block once per low half it is left with; constants by their values.
  const auto Visit = [](int Id, const MedVar &V) {
    return std::tuple{Id, keyOf(V), V.isConst() ? V.ConstVal : 0};
  };
  std::set<std::tuple<int, ValueKey, uint64_t>> Seen{Visit(Block.Id, Low)};
  std::vector<std::tuple<const MedBlock *, size_t, MedVar>> Work{
      {&Block, Before, Low}};
  while (!Work.empty()) {
    const auto [Current, End, Value] = Work.back();
    Work.pop_back();
    bool Ends = false;
    for (size_t I = std::min(End, Current->Ops.size()); !Ends && I-- > 0;) {
      const MedOp &Op = Current->Ops[I];
      const MedVar &Out = Op.Output;
      // The copy an entry seed makes of the incoming register is no write.
      if (Out.Kind == MedVar::Reg && Out.Size && Out.RegOff < High + Word &&
          High < Out.RegOff + Out.Size &&
          !(Op.Opcode == NdOp::COPY && isEntryLiveInValue(Func, Out, High))) {
        Ends = true;
      } else if (Op.CallSiteId && ClobberingCalls.count(Op.CallSiteId)) {
        if (!Gives(Value))
          return false;
        Ends = true;
      } else if (callClobbersRegister(Op, High, Word, TRI, Format)) {
        Ends = true;
      }
    }
    if (Ends)
      continue;
    if (!Current->ExceptionalPreds.empty())
      return false;
    if (Current->Preds.empty()) {
      if (EntryUnknown && !Gives(Value))
        return false;
      continue;
    }
    const PhiNode *Join = nullptr;
    for (const PhiNode &Phi : Current->Phis)
      if (keyOf(Phi.Output) == keyOf(Value))
        Join = &Phi;
    for (int Pred : Current->Preds) {
      const MedBlock *Next = Facts.block(Pred);
      if (!Next)
        return false;
      MedVar Entering = Value;
      if (Join) {
        const auto Arg =
            llvm::find_if(Join->Args, [&](const std::pair<int, MedVar> &A) {
              return A.first == Pred;
            });
        if (Arg == Join->Args.end())
          return false;
        Entering = Arg->second;
      }
      if (Seen.insert(Visit(Pred, Entering)).second)
        Work.emplace_back(Next, Next->Ops.size(), Entering);
    }
  }
  return true;
}

/// The operations that last write the register view at \p RegOff before op
/// \p Before of \p Block, on any path: a call that may change it among
/// them (callClobbersRegister).
std::vector<const MedOp *> reachingWrites(const BranchFacts &Facts,
                                          const MedBlock &Block, size_t Before,
                                          uint64_t RegOff, uint16_t Size,
                                          const TargetRegInfo &TRI,
                                          BinaryFormat Format) {
  std::vector<const MedOp *> Writes;
  std::set<int> Seen{Block.Id};
  std::vector<std::pair<const MedBlock *, size_t>> Work{{&Block, Before}};
  while (!Work.empty()) {
    const auto [Current, End] = Work.back();
    Work.pop_back();
    bool Written = false;
    for (size_t I = std::min(End, Current->Ops.size()); !Written && I-- > 0;) {
      const MedOp &Op = Current->Ops[I];
      const MedVar &Out = Op.Output;
      if ((Out.Kind == MedVar::Reg && Out.Size && Out.RegOff < RegOff + Size &&
           RegOff < Out.RegOff + Out.Size) ||
          callClobbersRegister(Op, RegOff, Size, TRI, Format)) {
        Writes.push_back(&Op);
        Written = true;
      }
    }
    if (!Written)
      for (int Pred : Current->Preds)
        if (const MedBlock *Next = Facts.block(Pred);
            Next && Seen.insert(Pred).second)
          Work.emplace_back(Next, Next->Ops.size());
  }
  return Writes;
}

/// Whether \p Caller reads the high half of the pair the call at op
/// \p CallIndex of \p Block returns only past an edge where its low half
/// differs from \p Constant.
bool highHalfReadOnlyPast(const MedFunc &Caller, const BranchFacts &Facts,
                          const MedBlock &Block, size_t CallIndex,
                          uint64_t Constant, uint64_t Low, uint64_t High,
                          uint16_t Word, const TargetRegInfo &TRI,
                          BinaryFormat Format) {
  const MedOp &Call = Block.Ops[CallIndex];
  const auto Overlaps = [&](const MedVar &V, uint64_t RegOff) {
    return V.Kind == MedVar::Reg && V.RegOff < RegOff + Word &&
           RegOff < V.RegOff + V.Size;
  };
  LowBits Lows;
  std::set<ValueKey> Highs;
  // What the call leaves in the high register as a clobber is the half too.
  for (const MedCallClobber &Clobber : Caller.CallClobbers)
    if (Clobber.CallSiteId == Call.CallSiteId && Overlaps(Clobber.Value, High))
      Highs.insert(keyOf(Clobber.Value));
  // A call no record replaced returns the low half alone.
  if (Call.Output.Kind == MedVar::Reg && Call.Output.RegOff == Low)
    Lows.emplace(keyOf(Call.Output), bytesMask(Call.Output.Size));
  // Where the call's record holds each half: its fields lie in order, each
  // as wide as its register's bytes (registerRecordExtracts), so a record of
  // a byte flag and a byte value holds the value at offset 1.
  std::optional<std::pair<uint64_t, uint64_t>> LowField, HighField;
  if (Call.Output.Kind == MedVar::Temp) {
    if (!Call.RegisterReturnFields)
      return false;
    uint64_t At = 0;
    for (const MedReturnReg &Field : *Call.RegisterReturnFields) {
      const uint64_t Bytes = Field.Size ? Field.Size : 8;
      if (Field.RegOff == Low)
        LowField.emplace(At, Bytes);
      if (Field.RegOff == High)
        HighField.emplace(At, Bytes);
      At += Bytes;
    }
  }
  const ValueKey Record = keyOf(Call.Output);
  for (const MedBlock &B : Caller.Blocks) {
    if (Call.Output.Kind != MedVar::Temp)
      break;
    for (const PhiNode &Phi : B.Phis)
      for (const auto &Arg : Phi.Args)
        if (keyOf(Arg.second) == Record)
          return false;
    for (const MedOp &Op : B.Ops)
      for (uint8_t I = 0; I < Op.NumInputs; ++I) {
        if (keyOf(Op.Inputs[I]) != Record || &Op == &Call)
          continue;
        if (Op.Opcode != NdOp::SUBBYTES || Op.NumInputs != 2 || I != 0 ||
            !Op.Inputs[1].isConst())
          return false;
        const uint64_t Offset = Op.Inputs[1].ConstVal;
        // The low half's low bytes.
        if (LowField && Offset == LowField->first &&
            Op.Output.Size <= LowField->second)
          Lows.emplace(keyOf(Op.Output), bytesMask(Op.Output.Size));
        // Any byte of the high half is a read of it.
        if (HighField && Offset < HighField->first + HighField->second &&
            HighField->first < Offset + Op.Output.Size)
          Highs.insert(keyOf(Op.Output));
      }
  }
  // Every read of the high half, through its copies and views.  A PHI that
  // takes the half from an edge past a test finding the low half other than
  // the constant holds a half some return set.  One that takes it from
  // another edge may hold a half no return set, and in a loop a later test
  // of this call's low half need not guard it: what such a join holds may
  // join again, but no read may take it (Joined).
  std::set<ValueKey> Carried(Highs), Joined;
  std::set<const MedOp *> Read;
  std::vector<std::pair<int, const MedOp *>> Reads;
  // Rounds over the caller until no copy, view or join of the half is new.
  for (bool Changed = !Carried.empty(); Changed;) {
    Changed = false;
    for (const MedBlock &B : Caller.Blocks) {
      for (const PhiNode &Phi : B.Phis)
        for (const auto &Arg : Phi.Args) {
          const ValueKey Taken = keyOf(Arg.second);
          if (!Carried.count(Taken) ||
              (!Joined.count(Taken) &&
               Facts.edgeDiffers(Arg.first, B.Id, Lows, Constant)))
            continue;
          Changed |= Carried.insert(keyOf(Phi.Output)).second;
          Changed |= Joined.insert(keyOf(Phi.Output)).second;
        }
      for (const MedOp &Op : B.Ops)
        for (uint8_t I = 0; I < Op.NumInputs; ++I) {
          const ValueKey Value = keyOf(Op.Inputs[I]);
          if (!Carried.count(Value))
            continue;
          const bool ViaJoin = Joined.count(Value) != 0;
          const bool Carries = (Op.Opcode == NdOp::COPY && Op.NumInputs == 1) ||
                               (Op.Opcode == NdOp::SUBBYTES && I == 0 &&
                                Op.NumInputs == 2 && Op.Inputs[1].isConst());
          if (Carries && Op.Output.Size && !Op.Output.isConst()) {
            Changed |= Carried.insert(keyOf(Op.Output)).second;
            if (ViaJoin)
              Changed |= Joined.insert(keyOf(Op.Output)).second;
            continue;
          }
          if (ViaJoin)
            return false;
          if (Read.insert(&Op).second)
            Reads.emplace_back(B.Id, &Op);
        }
    }
  }
  // A return of a caller whose record holds the high register, which the
  // half reaches from the call (left there by the call itself, or a copy),
  // hands it on.
  if (llvm::any_of(Caller.MultiReturn, [&](const MedReturnReg &Field) {
        return Field.RegOff == High;
      }))
    for (const MedBlock &B : Caller.Blocks)
      for (size_t I = 0; I < B.Ops.size(); ++I)
        if (B.Ops[I].Opcode == NdOp::RETURN)
          for (const MedOp *Write :
               reachingWrites(Facts, B, I, High, Word, TRI, Format)) {
            if (Write != &Call && !Carried.count(keyOf(Write->Output)))
              continue;
            if (Joined.count(keyOf(Write->Output)))
              return false;
            Reads.emplace_back(B.Id, &B.Ops[I]);
          }
  return llvm::all_of(Reads, [&](const std::pair<int, const MedOp *> &Read) {
    return Facts.differs(Read.first, Lows, Constant);
  });
}

} // namespace

void proveUnsetRecordFieldsUnread(const BinaryImage &Img,
                                  PipelineResult &Result,
                                  bool CallersComplete) {
  for (MedFunc &Func : Result.MedFuncs)
    Func.UnsetRecordFieldsUnread = false;
  // The direct branches to a function that no converted call accounts for
  // are found in x86-64 bytes only.
  const TargetRegInfo &TRI = getTargetRegInfo(Img.Arch);
  if (!CallersComplete || Img.Arch != Arch::X64 || TRI.IntReturnRegs.size() < 2)
    return;
  const uint64_t Low = TRI.IntReturnRegs[0], High = TRI.IntReturnRegs[1];
  const uint16_t Word = TRI.PointerSize;
  const BinaryFormat Format = Img.abiFormat();
  // Each pair whose paths that leave the high half as entered give the low
  // half one constant, by entry.  The high register's entry value may reach
  // nothing but returns.
  std::map<va_t, uint64_t> Unset;
  for (const MedFunc &Func : Result.MedFuncs) {
    if (Func.MultiReturn.size() != 2 || Func.MultiReturn[0].IsFP ||
        Func.MultiReturn[1].IsFP || Func.MultiReturn[0].RegOff != Low ||
        Func.MultiReturn[1].RegOff != High ||
        !unknownHighOnlyReturned(Func, High, Word))
      continue;
    const Definitions Defs(Func);
    const BranchFacts Facts(Func);
    std::set<uint32_t> ClobberingCalls;
    for (const MedCallClobber &Clobber : Func.CallClobbers)
      if (Clobber.Value.Kind == MedVar::Reg &&
          Clobber.Value.RegOff < High + Word &&
          High < Clobber.Value.RegOff + Clobber.Value.Size)
        ClobberingCalls.insert(Clobber.CallSiteId);
    const bool EntryUnknown = llvm::none_of(Func.Params, [&](const MedVar &P) {
      return P.RegOff != kNoParamReg && P.RegOff < High + Word &&
             High < P.RegOff + std::max<uint16_t>(P.Size, 1);
    });
    std::optional<uint64_t> Constant;
    bool Holds = true;
    for (const MedBlock &Block : Func.Blocks)
      for (size_t I = 0; Holds && I < Block.Ops.size(); ++I) {
        const MedOp &Op = Block.Ops[I];
        if (Op.Opcode != NdOp::RETURN)
          continue;
        Holds = Op.NumInputs &&
                unsetPathsGiveConstant(Func, Defs, Facts, Block, I,
                                       Op.Inputs[0], High, Word, TRI, Format,
                                       ClobberingCalls, EntryUnknown, Constant);
      }
    if (Holds && Constant)
      Unset.emplace(Func.Entry, *Constant);
  }
  if (Unset.empty())
    return;
  std::set<va_t> Candidates;
  for (const auto &Candidate : Unset)
    Candidates.insert(Candidate.first);
  const std::set<va_t> Referenced =
      referencedOutsideDirectCalls(Img, Result, Candidates);
  for (auto It = Unset.begin(); It != Unset.end();)
    It = Referenced.count(It->first) ? Unset.erase(It) : std::next(It);
  // The converted calls of each candidate, by address.
  std::map<va_t, std::set<va_t>> Calls;
  for (const MedFunc &Caller : Result.MedFuncs) {
    if (Unset.empty())
      break;
    std::optional<BranchFacts> Facts;
    for (const MedBlock &Block : Caller.Blocks)
      for (size_t I = 0; I < Block.Ops.size(); ++I) {
        const MedOp &Op = Block.Ops[I];
        if (Op.Opcode != NdOp::CALL || !Op.NumInputs || !Op.Inputs[0].isConst())
          continue;
        const auto Callee = Unset.find(Op.Inputs[0].ConstVal);
        if (Callee == Unset.end())
          continue;
        Calls[Callee->first].insert(Op.Addr);
        if (!Facts)
          Facts.emplace(Caller);
        if (!highHalfReadOnlyPast(Caller, *Facts, Block, I, Callee->second, Low,
                                  High, Word, TRI, Format))
          Unset.erase(Callee);
      }
  }
  // Code the run did not convert (a function refused before LowIR, or bytes
  // no function holds) may call a candidate too, so each direct branch the
  // image's bytes encode to one must be a call the run converted.  Its opcode
  // may follow prefixes a linker leaves (`addr32 call`), but it lies within
  // an instruction's length of that call's address: a call to a function
  // that returns falls through into code the run converted with it, which
  // holds no call the run missed.
  Candidates.clear();
  for (const auto &Candidate : Unset)
    Candidates.insert(Candidate.first);
  for (const X64DirectBranchSite &Site :
       findX64DirectBranchSites(Img, Candidates)) {
    const auto Known = Calls.find(Site.Target);
    const auto Converted = [&] {
      if (!Site.Call || Known == Calls.end())
        return false;
      const auto After = Known->second.upper_bound(Site.Opcode);
      return After != Known->second.begin() &&
             Site.Opcode - *std::prev(After) < x86::kMaxInstructionLen;
    };
    if (!Converted())
      Unset.erase(Site.Target);
  }
  for (MedFunc &Func : Result.MedFuncs)
    if (Unset.count(Func.Entry))
      Func.UnsetRecordFieldsUnread = true;
}

} // namespace neverd
