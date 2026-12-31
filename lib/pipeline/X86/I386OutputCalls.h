//===- I386OutputCalls.h - Prove byte-output method operands ---*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// Match integer method operands in linked i386 LowIR before binding a
/// DWARF member signature. This never substitutes a static call target.
//===----------------------------------------------------------------------===//

#ifndef NEVERD_LIB_PIPELINE_X86_I386OUTPUTCALLS_H
#define NEVERD_LIB_PIPELINE_X86_I386OUTPUTCALLS_H

#include "neverd/Limits.h"
#include "neverd/debug/DWARFLoader.h"
#include "neverd/ir/low/CallRegisterBody.h"
#include "neverd/ir/low/LowIR.h"
#include "neverd/lift/X86/X86Regs.h"
#include "neverd/loader/BinaryImage.h"
#include "neverd/loader/X86LinuxPatchSites.h"

#include "llvm/ADT/ArrayRef.h"
#include "llvm/ADT/DenseMap.h"
#include "llvm/ADT/DenseSet.h"
#include "llvm/ADT/STLExtras.h"
#include "llvm/ADT/STLFunctionalExtras.h"
#include "llvm/ADT/SmallVector.h"

#include <cstddef>
#include <cstdint>
#include <optional>
#include <utility>

namespace neverd {

// One word address, including the no-displacement form for a
// record's first member. The LOAD or STORE follows the extension.
inline bool i386WordAddress(llvm::ArrayRef<LowOp> Ops, uint64_t Base,
                            int64_t Displacement) {
  const auto &Copy = Ops[0], &Address = Ops.back();
  if (Copy.Opcode != NdOp::COPY || Copy.Inputs[0] != NdVar::reg(Base, 4) ||
      Address.Opcode != NdOp::INT_ZEXT)
    return false;
  if (Ops.size() == 2)
    return !Displacement && Address.Inputs[0] == Copy.Output;
  const auto &Offset = Ops[1];
  return Offset.Opcode == NdOp::INT_ADD && Offset.Inputs[0] == Copy.Output &&
         Offset.Inputs[1].isConst() &&
         Offset.Inputs[1].Offset == uint64_t(Displacement) &&
         Address.Inputs[0] == Offset.Output;
}

inline bool i386WordLoad(llvm::ArrayRef<LowOp> Ops, uint64_t Base,
                         int64_t Displacement) {
  const auto &Load = Ops.back();
  return Load.Opcode == NdOp::LOAD &&
         Load.MemoryAddressSpace == NdMemoryAddressSpace::Default &&
         Load.Output.Size == 4 &&
         Load.Inputs[0] == Ops[Ops.size() - 2].Output &&
         i386WordAddress(Ops.drop_back(), Base, Displacement);
}

// A table may select one of several methods, each receiving the
// same object, a computed index, and pointers to distinct byte locals.
// Build the call index lazily, only for a definition with matching DWARF
// site operands. A lost or ambiguous predecessor invalidates the proof.
class I386OutputCalls {
  using Site = DWARFDebugContext::I386OutputCall;
  using Slice = llvm::ArrayRef<LowOp>;
  const LowFunc *Owner = nullptr;
  using Position = std::pair<const LowBlock *, size_t>;
  llvm::SmallDenseMap<va_t, Position, 8> Calls;
  size_t Work = 0;
  int32_t Home = 0;
  std::optional<size_t> SavedAt;

  static Slice instruction(const LowBlock &B, size_t I) {
    const auto &Inst = B.InstructionBoundaries[I];
    return Slice(B.Ops).slice(Inst.FirstOp, Inst.OpCount);
  }

  static bool family(NdVar V, uint64_t R) {
    return V.isReg() && V.Offset / 8 == R / 8;
  }

  static bool saved(NdVar V) {
    using namespace x86reg;
    return V == NdVar::reg(RBX, 4) || V == NdVar::reg(RSI, 4) ||
           V == NdVar::reg(RDI, 4);
  }

  static bool push(Slice Ops, uint64_t Reg) {
    const auto SP = NdVar::reg(x86reg::RSP, 4);
    return Ops.size() == 2 && Ops[0].Opcode == NdOp::INT_SUB &&
           Ops[0].Output == SP && Ops[0].Inputs[0] == SP &&
           Ops[0].Inputs[1].isConst() && Ops[0].Inputs[1].Offset == 4 &&
           Ops[1].Opcode == NdOp::STORE && Ops[1].Inputs[0] == SP &&
           Ops[1].Inputs[1] == NdVar::reg(Reg, 4) &&
           Ops[1].MemoryAddressSpace == NdMemoryAddressSpace::Default;
  }

  // mov r32,[base+offset] or lea r32,[base+offset]. A computation
  // using another base, a scaled index or a segment override is not one.
  static bool word(Slice Ops, uint64_t Base, uint64_t Dest, int32_t &Offset,
                   bool Address = false) {
    if (Ops.size() != 5 || Ops.back().Opcode != NdOp::COPY ||
        Ops.back().Output != NdVar::reg(Dest, 4) ||
        Ops.back().Inputs[0] != Ops[3].Output)
      return false;
    Offset = int32_t(Ops[1].Inputs[1].Offset);
    if (!Address)
      return i386WordLoad(Ops.drop_back(), Base, Offset);
    return i386WordAddress(Ops.take_front(3), Base, Offset) &&
           Ops[3].Opcode == NdOp::SUBBYTES && Ops[3].Output.Size == 4 &&
           Ops[3].Inputs[0] == Ops[2].Output && Ops[3].Inputs[1].isConst() &&
           !Ops[3].Inputs[1].Offset;
  }

  static bool frameStore(Slice Ops, int32_t &Offset) {
    if (Ops.size() != 4 || Ops.back().Opcode != NdOp::STORE ||
        Ops.back().Inputs[0] != Ops[2].Output ||
        Ops.back().MemoryAddressSpace != NdMemoryAddressSpace::Default)
      return false;
    Offset = int32_t(Ops[1].Inputs[1].Offset);
    return i386WordAddress(Ops.take_front(3), x86reg::RBP, Offset);
  }

  bool index(const BinaryImage &Image, const LowFunc &F) {
    using namespace x86reg;
    if (F.AnalysisOnly || Image.functionHasBytePatch(F.Entry) ||
        !lowBlocksShowEveryEntry(CallRegisterBodyView(F)))
      return false;
    bool SavedBP = false, Frame = false;
    Work = limits::kMaxCallSetupStackProofWork;
    for (auto [I, B] : llvm::enumerate(F.Blocks)) {
      if (B.Id != int(I) || !B.ExceptionalPreds.empty() ||
          !B.ExceptionalSuccs.empty() || B.Ops.size() >= Work ||
          (!Image.BytePatchRanges.empty() &&
           Image.hasBytePatchIn(B.StartAddr, B.EndAddr - B.StartAddr)))
        return false;
      Work -= B.Ops.size();
      for (auto [J, Inst] : llvm::enumerate(B.InstructionBoundaries)) {
        if (!Inst.OpCount)
          continue;
        const auto Ops = instruction(B, J);
        const auto &Op = Ops.back();
        const bool WritesBP = llvm::any_of(
            Ops, [](const LowOp &O) { return family(O.Output, RBP); });
        if (Frame && WritesBP) {
          // A terminal epilogue may restore EBP. Never index calls
          // past that point, or carry the old CFA into a successor.
          if (!B.Succs.empty() || B.Ops.back().Opcode != NdOp::RETURN)
            return false;
          break;
        }
        if (Op.Opcode == NdOp::CALL || Op.Opcode == NdOp::INDIR_CALL) {
          if (Inst.Address == F.Entry && Op.Opcode == NdOp::CALL &&
              Op.Inputs[0].isConst() &&
              isX86LinuxPlainReturn(Image, Op.Inputs[0].Offset))
            continue;
          if ((!Home && !SavedAt) ||
              !Calls.try_emplace(Inst.Address + Inst.Size, &B, J).second)
            return false;
        }
        if (!Home && !SavedAt) {
          if (I || llvm::any_of(Ops, [](const LowOp &O) {
                return family(O.Output, RAX) || O.Opcode == NdOp::INTRINSIC;
              }))
            return false;
          if (WritesBP) {
            // A conventional push %ebp; mov %esp,%ebp puts the CFA
            // exactly eight bytes above the base of this frame.
            if (!SavedBP || Ops.size() != 1 || Op.Opcode != NdOp::COPY ||
                Op.Output != NdVar::reg(RBP, 4) ||
                Op.Inputs[0] != NdVar::reg(RSP, 4))
              return false;
            Frame = true;
          } else if (!Frame) {
            if (SavedBP || !push(Ops, RBP))
              return false;
            SavedBP = true;
          } else if (Ops.size() == 1 && Op.Opcode == NdOp::COPY &&
                     saved(Op.Output) && Op.Inputs[0] == NdVar::reg(RAX, 4))
            SavedAt = J;
        }
        int32_t At;
        if (SavedAt || !frameStore(Ops, At))
          continue;
        if (!Home && Frame && Op.Inputs[1] == NdVar::reg(RAX, 4) && At <= -4 &&
            At % 4 == 0 && At > INT32_MIN + 8)
          Home = At;
        else if (Home && int64_t(At) < Home + 4 &&
                 int64_t(At) + Op.Inputs[1].Size > Home)
          return false;
      }
    }
    return Home || SavedAt;
  }

  // Follow all reaching definitions, including backedges. A missing
  // definition, a conflicting store or exhausted budget rejects the site.
  bool allDefinitions(
      const LowBlock &Start, size_t End,
      llvm::function_ref<std::optional<bool>(const LowBlock &, size_t, Slice)>
          Prove) {
    llvm::SmallVector<Position, 8> Todo{{&Start, End}};
    llvm::SmallDenseSet<int, 8> Seen;
    bool Found = false;
    while (!Todo.empty()) {
      auto [B, I] = Todo.pop_back_val();
      bool Reached = false;
      while (I) {
        if (!Work)
          return false;
        --Work;
        const auto Ops = instruction(*B, --I);
        const auto Result = Prove(*B, I, Ops);
        if (!Result)
          continue;
        if (!*Result)
          return false;
        Reached = Found = true;
        break;
      }
      if (Reached)
        continue;
      if (B->Preds.empty())
        return false;
      for (int Pred : B->Preds) {
        if (unsigned(Pred) >= Owner->Blocks.size() || !Work)
          return false;
        --Work;
        const auto &P = Owner->Blocks[Pred];
        if (Seen.insert(Pred).second)
          Todo.emplace_back(&P, P.InstructionBoundaries.size());
      }
    }
    return Found;
  }

  bool reload(const LowBlock &Start, size_t End, uint64_t Reg) {
    return allDefinitions(
        Start, End,
        [&](const LowBlock &B, size_t I, Slice Ops) -> std::optional<bool> {
          if (llvm::none_of(Ops, [&](const LowOp &Op) {
                return family(Op.Output, Reg) ||
                       family(Op.Output, x86reg::RBP) ||
                       Op.Opcode == NdOp::INTRINSIC;
              }))
            return std::nullopt;
          if (SavedAt)
            return !B.Id && *SavedAt == I;
          int32_t At;
          return word(Ops, x86reg::RBP, Reg, At) && At == Home;
        });
  }

  // A loop may keep the receiver in a saved register and reload its
  // index and byte pointer from two separate stack words. Each path
  // must first pair an index with the address of the same local; later
  // iterations may advance the index without rewriting the pointer.
  std::optional<Site> reloaded(const LowBlock &B, size_t I, uint64_t Target) {
    using namespace x86reg;
    if (I < 5 || I + 1 >= B.InstructionBoundaries.size())
      return std::nullopt;
    const auto AX = NdVar::reg(RAX, 4);
    const auto Test = instruction(B, I + 1);
    const auto Receiver = instruction(B, --I);
    if (Test.empty() || Test.front().Opcode != NdOp::INT_AND ||
        Test.front().Inputs[0] != AX || Test.front().Inputs[1] != AX ||
        Receiver.size() != 1 || Receiver[0].Opcode != NdOp::COPY ||
        Receiver[0].Output != AX || !saved(Receiver[0].Inputs[0]) ||
        Receiver[0].Inputs[0].Offset == Target)
      return std::nullopt;
    Site S{};
    S.SavedRegister = Receiver[0].Inputs[0].Offset;
    int32_t Table, Member, Index, Output;
    const auto Spill = [](int32_t D) {
      return D < 0 && D > INT32_MIN + 8 && D % 4 == 0;
    };
    if (!word(instruction(B, --I), RAX, Target, Member) || Member <= 0 ||
        Member % 4 || !word(instruction(B, --I), RBP, RDX, Index) ||
        !Spill(Index) || !word(instruction(B, --I), RBP, RCX, Output) ||
        !Spill(Output) || Output == Index ||
        !word(instruction(B, --I), S.SavedRegister, RAX, Table) || Table <= 0 ||
        Table % 4 || !reload(B, I, S.SavedRegister))
      return std::nullopt;
    const auto ProvePair = [&](const LowBlock &Block, size_t J,
                               Slice Ops) -> std::optional<bool> {
      int32_t At;
      if (!frameStore(Ops, At)) {
        if (llvm::any_of(Ops, [](const LowOp &O) {
              return O.Opcode == NdOp::INTRINSIC ||
                     (O.Opcode == NdOp::STORE &&
                      O.Inputs[0] != NdVar::reg(RSP, 4));
            }))
          return false;
        return std::nullopt;
      }
      const auto Source = Ops.back().Inputs[1];
      const auto Overlaps = [&](int32_t D) {
        return At < D + 4 && int64_t(At) + Source.Size > D;
      };
      if (Overlaps(Index) &&
          (At != Index || !Source.isConst() || Source.Size != 4))
        return false;
      if (!Overlaps(Output))
        return std::nullopt;
      if (At != Output || Source != AX || J < 2)
        return false;
      const auto Value = instruction(Block, J - 1);
      int32_t Local;
      if (!frameStore(Value, At) || At != Index ||
          !Value.back().Inputs[1].isConst() ||
          Value.back().Inputs[1].Size != 4 ||
          !word(instruction(Block, J - 2), RBP, RAX, Local, true) ||
          Local >= 0 || Local <= INT32_MIN + 8 ||
          (Local >= Output && Local < Output + 4) ||
          (Local >= Index && Local < Index + 4) ||
          (S.FirstCFA && S.FirstCFA != Local - 8))
        return false;
      S.FirstCFA = Local - 8;
      return true;
    };
    if (!allDefinitions(B, I, ProvePair))
      return std::nullopt;
    S.Count = 1;
    S.Table = Table;
    S.Member = Member;
    S.Reload = Site::Spills{Index - 8, Output - 8};
    return S;
  }

  // Keep the ordinary result carrier unless the very next operation
  // group overwrites EAX before reading any of its views.
  bool ignoresResult(const LowBlock &B, size_t I) const {
    const LowBlock *Next = &B;
    if (I == B.InstructionBoundaries.size() ||
        (B.InstructionBoundaries[I].OpCount &&
         instruction(B, I).back().Opcode == NdOp::BRANCH)) {
      if (B.Succs.size() != 1 ||
          unsigned(B.Succs.front()) >= Owner->Blocks.size())
        return false;
      Next = &Owner->Blocks[B.Succs.front()];
      I = 0;
    }
    if (I >= Next->InstructionBoundaries.size())
      return false;
    const auto Ops = instruction(*Next, I);
    if (Ops.empty() || Ops.back().Opcode != NdOp::COPY ||
        Ops.back().Output != NdVar::reg(x86reg::RAX, 4))
      return false;
    for (const auto &Op : Ops) {
      if (Op.Opcode == NdOp::INTRINSIC || Op.Opcode == NdOp::CALL ||
          Op.Opcode == NdOp::INDIR_CALL)
        return false;
      for (unsigned J = 0; J < Op.NumInputs; ++J)
        if (family(Op.Inputs[J], x86reg::RAX))
          return false;
    }
    return true;
  }

public:
  std::optional<Site> lookup(const BinaryImage &Image, const LowFunc &F,
                             va_t PC, uint64_t Target) {
    using namespace x86reg;
    if (Owner != &F) {
      Owner = &F;
      Calls.clear();
      Home = 0;
      SavedAt.reset();
      if (!index(Image, F))
        Calls.clear();
    }
    const auto It = Calls.find(PC);
    if (It == Calls.end())
      return std::nullopt;
    auto [B, I] = It->second;
    if (SavedAt)
      return reloaded(*B, I, Target);
    if (!I || B->Preds.size() != 1 ||
        unsigned(B->Preds.front()) >= F.Blocks.size() ||
        !ignoresResult(*B, I + 1))
      return std::nullopt;
    const auto &Guard = F.Blocks[B->Preds.front()];
    if (Guard.Succs.size() != 2 || !Guard.hasSucc(B->Id) ||
        Guard.InstructionBoundaries.size() + I > Work)
      return std::nullopt;
    Work -= Guard.InstructionBoundaries.size() + I;
    const auto AX = NdVar::reg(RAX, 4);
    Site S{};
    S.HomeCFA = Home - 8;
    int32_t D;
    const auto Receiver = instruction(*B, --I);
    if (Receiver.size() == 1 && Receiver[0].Opcode == NdOp::COPY &&
        Receiver[0].Output == AX && saved(Receiver[0].Inputs[0]) &&
        Receiver[0].Inputs[0].Offset != Target)
      S.SavedRegister = Receiver[0].Inputs[0].Offset;
    else if (!word(Receiver, RBP, RAX, D) || D != Home)
      return std::nullopt;

    // The ECX value at the call is the first byte. Each earlier push
    // consumes the preceding ECX assignment, in reverse stack order.
    bool NeedOutput = true;
    while (I) {
      auto Ops = instruction(*B, --I);
      if (word(Ops, RAX, Target, D)) {
        if (S.Member || D <= 0 || D % 4)
          return std::nullopt;
        S.Member = D;
      } else if (NeedOutput && word(Ops, RBP, RCX, D, true)) {
        if (D >= 0 || D <= INT32_MIN + 8 ||
            S.Count >= limits::kMaxBoundSourceCallArgs - 2)
          return std::nullopt;
        if (!S.Count)
          S.FirstCFA = D - 8;
        else if (D - 8 != S.FirstCFA + S.Count)
          return std::nullopt;
        ++S.Count;
        NeedOutput = false;
      } else if (!NeedOutput && push(Ops, RCX))
        NeedOutput = true;
      else
        return std::nullopt;
    }
    if (!S.Member || !S.Count ||
        S.Count + NeedOutput > limits::kMaxBoundSourceCallArgs - 2)
      return std::nullopt;
    S.Count += NeedOutput;

    // The selection edge must carry the table load, the computed index
    // and any output pointer pushed before the first local LEA.
    bool Table = false, Base = false;
    static_assert(limits::kMaxBoundSourceCallArgs <= 64);
    uint64_t Initialized = 0;
    size_t G = Guard.InstructionBoundaries.size();
    while (G) {
      auto Ops = instruction(Guard, --G);
      if (Ops.empty())
        continue;
      const auto &Op = Ops.back();
      if (frameStore(Ops, D)) {
        const int64_t N = int64_t(D) - S.FirstCFA - 8;
        if (N < 0 || N >= S.Count || !Op.Inputs[1].isConst() ||
            Op.Inputs[1].Size != 1 || (Initialized & (1ull << N)))
          return std::nullopt;
        Initialized |= 1ull << N;
      } else if (!Table &&
                 word(Ops, S.SavedRegister ? S.SavedRegister : RAX, RAX, D)) {
        if (D <= 0 || D % 4)
          return std::nullopt;
        S.Table = D;
        Table = true;
        if (S.SavedRegister)
          Base = reload(Guard, G, S.SavedRegister);
      } else if (Table && !S.SavedRegister && !Base && word(Ops, RBP, RAX, D) &&
                 D == Home)
        Base = true;
      else if (NeedOutput && word(Ops, RBP, RCX, D, true) &&
               D == S.FirstCFA + S.Count + 7)
        NeedOutput = false;
      else if (!S.IndexRegister && saved(Ops.front().Inputs[0]) &&
               word(Ops, Ops.front().Inputs[0].Offset, RDX, D, true)) {
        S.IndexRegister = Ops.front().Inputs[0].Offset;
        if (S.IndexRegister == Target || S.IndexRegister == S.SavedRegister)
          return std::nullopt;
        S.Bias = D;
      } else if (llvm::any_of(Ops, [&](const LowOp &O) {
                   return O.Opcode == NdOp::CALL ||
                          O.Opcode == NdOp::INDIR_CALL ||
                          O.Opcode == NdOp::STORE ||
                          O.Opcode == NdOp::INTRINSIC ||
                          (O.Output.isReg() && O.Output.Offset < R8 &&
                           !family(O.Output, Target));
                 }))
        return std::nullopt;
      if (Table && Base && !NeedOutput && S.IndexRegister &&
          Initialized == (1ull << S.Count) - 1)
        return S;
    }
    return std::nullopt;
  }
};

} // namespace neverd

#endif // NEVERD_LIB_PIPELINE_X86_I386OUTPUTCALLS_H
