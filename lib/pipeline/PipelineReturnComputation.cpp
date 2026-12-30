//===- PipelineReturnComputation.cpp - Results made for a return ----------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// Finds, in the machine code a function was lifted from, an instruction that
/// computes the integer return register for a return alone: `mov eax, r12d`
/// ahead of an epilogue.  A compiler leaves no instruction whose result
/// nothing reads, so one shows the function means to return a value.
///
//===----------------------------------------------------------------------===//

#include "PipelineReturnModelingDetail.h"

#include "neverd/ir/TargetRegInfo.h"
#include "neverd/ir/low/LowIR.h"
#include "neverd/ir/low/LowIntrinsicEffects.h"
#include "neverd/ir/low/SEHLocalUnwindProtocol.h"
#include "neverd/ir/med/X86/X86RegistrationFrame.h"
#include "neverd/pipeline/Limits.h"

#include "llvm/ADT/DenseMap.h"
#include "llvm/ADT/DenseSet.h"
#include "llvm/ADT/STLExtras.h"
#include "llvm/ADT/SmallVector.h"

#include <cstddef>
#include <cstdint>
#include <iterator>
#include <optional>
#include <utility>

namespace neverd {
namespace {

/// Whether an operation only computes its output from its operands.
bool onlyComputes(const LowOp &Op) {
  return Op.Opcode != NdOp::NOP && Op.Opcode != NdOp::BRANCH &&
         Op.Opcode != NdOp::COND_BR && Op.Opcode != NdOp::RETURN &&
         Op.Opcode != NdOp::INTRINSIC && !opcodeMayRaise(Op.Opcode) &&
         Op.MemoryOrdering == NdMemoryOrdering::None &&
         Op.MemoryAddressSpace == NdMemoryAddressSpace::Default;
}

/// Whether an operation hands its first operand on, whole or in part.
bool onlyMoves(NdOp Opcode) {
  return Opcode == NdOp::COPY || Opcode == NdOp::INT_ZEXT ||
         Opcode == NdOp::INT_SEXT || Opcode == NdOp::SUBBYTES;
}

class ReturnComputation {
public:
  ReturnComputation(const LowFunc &Low, const TargetRegInfo &TRI)
      : Low(Low), TRI(TRI) {
    for (size_t I = 0; I < Low.Blocks.size(); ++I)
      IndexOf.try_emplace(Low.Blocks[I].Id, I);
  }

  bool found() {
    llvm::DenseSet<std::pair<size_t, size_t>> Seen;
    for (size_t B = 0; B < Low.Blocks.size(); ++B)
      for (size_t K = 0; K < Low.Blocks[B].Ops.size(); ++K)
        // Apply the same exit test as the MedIR return summary. A filter
        // computes a disposition in EAX for the dispatcher alone.
        if (Low.Blocks[B].Ops[K].Opcode == NdOp::RETURN &&
            !isRegistrationDisplayRuntimeReturn(Low, Low.Blocks[B].Ops[K].Addr))
          for (const auto &[Block, Op] :
               writesReaching(B, K, TRI.IntReturnReg, TRI.FullRegWidth,
                              /*PastCalls=*/false))
            if (Seen.insert({Block, Op}).second && madeForReturn(Block, Op))
              return true;
    return false;
  }

private:
  using Site = std::pair<size_t, size_t>;
  const LowFunc &Low;
  const TargetRegInfo &TRI;
  llvm::DenseMap<int, size_t> IndexOf;

  static bool overlaps(const NdVar &V, uint64_t Offset, uint64_t Size) {
    return V.isReg() && V.Size && V.Offset < Offset + Size &&
           Offset < V.Offset + V.Size;
  }

  /// Whether writing \p V replaces every byte of the register of \p Size
  /// bytes at \p Offset.
  bool replaces(const NdVar &V, uint64_t Offset, uint64_t Size) const {
    return overlaps(V, Offset, Size) &&
           ((V.Offset <= Offset && V.Offset + V.Size >= Offset + Size) ||
            TRI.writeZeroExtends(V.Offset, V.Size));
  }

  /// Whether \p Op may leave or read registers its operands do not name.
  static bool leaves(const LowOp &Op) {
    return Op.Opcode == NdOp::CALL || Op.Opcode == NdOp::INDIR_CALL ||
           Op.Opcode == NdOp::INDIR_BR ||
           (Op.Opcode == NdOp::INTRINSIC &&
            !lowIntrinsicHasOnlyValueEffects(Op));
  }

  /// The operations that last write the register of \p Size bytes at \p Offset
  /// on some way to operation \p Before of the block at \p Block.  The entry
  /// ends a way, and so does a call unless the search goes \p PastCalls, as it
  /// does for a register that keeps a value across them.
  llvm::SmallVector<Site, 4> writesReaching(size_t Block, size_t Before,
                                            uint64_t Offset, uint64_t Size,
                                            bool PastCalls) const {
    llvm::SmallVector<Site, 4> Writes;
    llvm::DenseSet<size_t> Seen;
    llvm::SmallVector<Site, 8> Work{{Block, Before}};
    while (!Work.empty()) {
      auto [B, K] = Work.pop_back_val();
      const LowBlock &At = Low.Blocks[B];
      bool Ended = false;
      while (K && !Ended) {
        const LowOp &Op = At.Ops[--K];
        if (overlaps(Op.Output, Offset, Size)) {
          Writes.push_back({B, K});
          Ended = true;
        } else if (!PastCalls && leaves(Op)) {
          Ended = true;
        }
      }
      if (Ended)
        continue;
      for (int Id : At.Preds)
        if (const auto Pred = IndexOf.find(Id);
            Pred != IndexOf.end() && Seen.insert(Pred->second).second) {
          if (Seen.size() > limits::pipeline::kReturnComputationWalkBlocks)
            return Writes;
          Work.push_back({Pred->second, Low.Blocks[Pred->second].Ops.size()});
        }
    }
    return Writes;
  }

  /// Whether the instruction of the operation at \p At only computes the
  /// return register, not as a constant or as what another register held on
  /// entry, and no way on from it reads that before a return.
  bool madeForReturn(size_t Block, size_t At) const {
    const auto &Ops = Low.Blocks[Block].Ops;
    size_t First = At, End = At + 1;
    while (First && Ops[First - 1].Addr == Ops[At].Addr)
      --First;
    while (End < Ops.size() && Ops[End].Addr == Ops[At].Addr)
      ++End;
    bool Moves = true, Reads = false, Written = false;
    llvm::SmallVector<uint64_t, 6> Flags;
    for (size_t K = First; K < End; ++K) {
      const LowOp &Op = Ops[K];
      if (!onlyComputes(Op))
        return false;
      if (Op.Output.isReg()) {
        if (TRI.isFlag(Op.Output.Offset, Op.Output.Size)) {
          Flags.push_back(Op.Output.Offset);
          continue;
        }
        if (!overlaps(Op.Output, TRI.IntReturnReg, TRI.FullRegWidth))
          return false;
      }
      Moves &= onlyMoves(Op.Opcode);
      // `xor eax, eax` and `sub eax, eax` read nothing.
      const bool Clears =
          (Op.Opcode == NdOp::INT_XOR || Op.Opcode == NdOp::INT_SUB) &&
          Op.NumInputs == 2 && Op.Inputs[0] == Op.Inputs[1];
      for (unsigned N = 0; N < Op.NumInputs && !Clears; ++N) {
        const NdVar &In = Op.Inputs[N];
        if (!In.isReg())
          continue;
        // The extension of what the instruction wrote itself.
        const bool Own =
            llvm::any_of(llvm::make_range(Ops.begin() + First, Ops.begin() + K),
                         [&](const LowOp &Before) {
                           return replaces(Before.Output, In.Offset, In.Size);
                         });
        if (Own)
          continue;
        Reads = true;
        Written |= TRI.isFlag(In.Offset, In.Size) ||
                   !writesReaching(Block, First, In.Offset, In.Size,
                                   /*PastCalls=*/true)
                        .empty();
      }
    }
    return Reads && (Written || !Moves) && unreadFrom(Block, End, Flags);
  }

  /// Whether no way from operation \p Next of the block at \p Block on reads
  /// the return register or one of \p Flags before a return or another value
  /// of it.
  bool unreadFrom(size_t Block, size_t Next,
                  llvm::ArrayRef<uint64_t> Flags) const {
    struct Way {
      size_t Block, Next;
      llvm::SmallVector<uint64_t, 6> Flags;
    };
    llvm::DenseMap<size_t, llvm::SmallVector<uint64_t, 6>> Seen;
    llvm::SmallVector<Way, 8> Work;
    Work.push_back({Block, Next, {Flags.begin(), Flags.end()}});
    unsigned Steps = 0;
    while (!Work.empty()) {
      Way W = Work.pop_back_val();
      if (++Steps > limits::pipeline::kReturnComputationWalkBlocks)
        return false;
      const LowBlock &At = Low.Blocks[W.Block];
      bool Held = true, Ended = false;
      for (size_t K = W.Next; K < At.Ops.size() && !Ended; ++K) {
        const LowOp &Op = At.Ops[K];
        if (Op.Opcode == NdOp::RETURN) {
          Ended = true;
          break;
        }
        for (unsigned N = 0; N < Op.NumInputs; ++N)
          if ((Held &&
               overlaps(Op.Inputs[N], TRI.IntReturnReg, TRI.FullRegWidth)) ||
              llvm::any_of(W.Flags, [&](uint64_t Flag) {
                return overlaps(Op.Inputs[N], Flag, 1);
              }))
            return false;
        if (leaves(Op))
          return false;
        Held &= !replaces(Op.Output, TRI.IntReturnReg, TRI.FullRegWidth);
        if (Op.Output.isReg())
          llvm::erase(W.Flags, Op.Output.Offset);
        Ended = !Held && W.Flags.empty();
      }
      if (Ended)
        continue;
      // A block that goes on nowhere may leave for another function.
      if (At.Succs.empty() && !At.Ops.empty() &&
          (At.Ops.back().Opcode == NdOp::BRANCH ||
           At.Ops.back().Opcode == NdOp::COND_BR))
        return false;
      // A register replaced while a flag still counts reads as held on.
      for (int Id : At.Succs) {
        const auto Succ = IndexOf.find(Id);
        if (Succ == IndexOf.end())
          return false;
        auto [Known, New] = Seen.try_emplace(Succ->second, W.Flags);
        if (!New) {
          const bool More = llvm::any_of(W.Flags, [&](uint64_t Flag) {
            return !llvm::is_contained(Known->second, Flag);
          });
          if (!More)
            continue;
          Known->second = W.Flags;
        }
        Work.push_back({Succ->second, 0, W.Flags});
      }
    }
    return true;
  }
};

} // namespace

bool computesResultForReturn(const LowFunc &Low, const TargetRegInfo &TRI) {
  return Low.hasCompleteLiftCoverage() && ReturnComputation(Low, TRI).found();
}

} // namespace neverd
