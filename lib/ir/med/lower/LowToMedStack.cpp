//===- LowToMedStack.cpp - LowIR stack analysis --------------------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// Stack-slot analysis for the LowIR to MedIR conversion.
///
//===----------------------------------------------------------------------===//

#include "../../StackOffsetRange.h"

#include "neverd/Limits.h"
#include "neverd/ir/SourceStackFrame.h"
#include "neverd/ir/TargetRegInfo.h"
#include "neverd/ir/low/LowIntrinsicEffects.h"
#include "neverd/ir/low/LowScalarConstant.h"
#include "neverd/ir/med/LowToMed.h"
#include "neverd/ir/med/LowToMedError.h"
#include "neverd/loader/BinaryImage.h"

#include "llvm/ADT/STLFunctionalExtras.h"

#include <algorithm>
#include <functional>
#include <limits>
#include <map>
#include <optional>
#include <queue>
#include <set>
#include <string>
#include <tuple>
#include <vector>

namespace neverd {

namespace {

// `and rsp, -32` (and AArch64 `and sp, sp, #-16`) realigns the stack pointer.
// The pointer can drop by at most Align-1 bytes; those bytes must be inside
// the synthetic frame or later [rsp+k] YMM/vector spills go out of the alloca.
bool stackAlignMaskSlop(const NdVar &C, int64_t &Slop) {
  if (!C.isConst() || C.Size == 0 || C.Size > 8)
    return false;
  unsigned Bits = static_cast<unsigned>(C.Size) * 8u;
  uint64_t U = C.Offset;
  if (Bits < 64)
    U &= (UINT64_C(1) << Bits) - 1;
  int64_t S = 0;
  if (Bits == 64)
    S = static_cast<int64_t>(U);
  else {
    const uint64_t Sign = UINT64_C(1) << (Bits - 1);
    if (U & Sign)
      S = static_cast<int64_t>(U | ~((UINT64_C(1) << Bits) - 1));
    else
      S = static_cast<int64_t>(U);
  }
  if (S >= 0)
    return false;
  const uint64_t Align = uint64_t{0} - static_cast<uint64_t>(S);
  if (Align < 8 || Align > 256 || (Align & (Align - 1)) != 0)
    return false;
  Slop = static_cast<int64_t>(Align - 1);
  return true;
}

using VnStorage = std::pair<VnodeSpace, uint64_t>;
using FrameState = std::map<VnStorage, StackOffsetRange>;

/// Propagate frame extents on ordinary CFG edges. Only the entry has an
/// implicit SP. A join must cover both arms' possible accesses; it proves
/// neither an exact displacement nor a register's value at a use.
void visitFrameStates(
    const LowFunc &Low, uint64_t StackPointer,
    llvm::function_ref<void(const LowBlock &, FrameState &, bool Collect)>
        Transfer) {
  if (Low.Blocks.empty())
    return;
  const size_t N = Low.Blocks.size();
  std::map<int, size_t> Index;
  // Single-block LowIR producers may omit the block's address.
  size_t Entry = 0;
  for (size_t I = 0; I < N; ++I) {
    Index.emplace(Low.Blocks[I].Id, I);
    if (Low.Blocks[I].StartAddr == Low.Entry &&
        Low.Blocks[Entry].StartAddr != Low.Entry)
      Entry = I;
  }
  struct BlockState {
    FrameState In;
    size_t Post = 0;
    unsigned Visits = 0;
    bool Reached = false;
    bool Queued = false;
  };
  std::vector<BlockState> States(N);
  // Visit forward edges in reverse postorder. An acyclic join can have
  // arbitrarily many predecessors at different depths: widening it would
  // discard a finite extreme (and potentially miss a real load). Only a
  // backedge can keep a bound moving. Use an explicit stack for deep CFGs.
  std::vector<std::pair<size_t, size_t>> DFS{{Entry, 0}};
  States[Entry].Reached = true;
  size_t Post = 0;
  while (!DFS.empty()) {
    auto &[I, Edge] = DFS.back();
    const auto &Succs = Low.Blocks[I].Succs;
    if (Edge == Succs.size()) {
      States[I].Post = ++Post;
      DFS.pop_back();
      continue;
    }
    auto It = Index.find(Succs[Edge++]);
    if (It != Index.end() && !States[It->second].Reached) {
      States[It->second].Reached = true;
      DFS.emplace_back(It->second, 0);
    }
  }
  States[Entry].In[{VnodeSpace::REG, StackPointer}] = {};
  States[Entry].Queued = true;
  std::priority_queue<std::pair<size_t, size_t>> Work;
  Work.emplace(States[Entry].Post, Entry);
  while (!Work.empty()) {
    const size_t I = Work.top().second;
    Work.pop();
    States[I].Queued = false;
    ++States[I].Visits;
    const auto &Blk = Low.Blocks[I];
    if (Blk.Succs.empty())
      continue;
    FrameState Out = States[I].In;
    Transfer(Blk, Out, false);
    for (int Id : Blk.Succs) {
      const auto It = Index.find(Id);
      if (It == Index.end())
        continue;
      BlockState &Next = States[It->second];
      bool Changed = Next.Visits == 0;
      const bool Widen = Next.Post >= States[I].Post &&
                         Next.Visits >= limits::kStackOffsetWideningJoins;
      for (const auto &[Key, Range] : Out) {
        auto [Pos, Fresh] = Next.In.try_emplace(Key, Range);
        if (Fresh) {
          Changed = true;
          continue;
        }
        const auto Old = Pos->second;
        Pos->second.include(Range, Widen);
        Changed |= Old != Pos->second;
      }
      if (Changed && !Next.Queued) {
        Next.Queued = true;
        Work.emplace(Next.Post, It->second);
      }
    }
  }
  // Collect only after convergence: an intermediate iteration must not
  // create locals or consume variable IDs. Exceptional entries have no
  // implicit normal incoming SP; their runtime frame is modeled separately.
  for (size_t I = 0; I < N; ++I)
    if (States[I].Reached)
      Transfer(Low.Blocks[I], States[I].In, true);
}

} // namespace

void LowToMedConverter::analyzeStack(
    const LowFunc &Low, const std::map<const LowOp *, uint32_t> &CallPops) {
  std::set<std::pair<int64_t, uint16_t>> SeenSlots;

  const auto &TRI = getTargetRegInfo(TargetArch);
  // Only SP has an architectural stack meaning.  A nominal frame-pointer
  // register is an ordinary callee-saved register until an SP-derived
  // definition below proves that it actually holds a frame address.
  auto IsImplicitFrameBase = [&TRI](const NdVar &VN) -> bool {
    if (!VN.isReg())
      return false;
    return TRI.isStackPointer(VN.Offset);
  };

  auto AddSlot = [&](int64_t Disp, uint16_t Sz) {
    if (SeenSlots.insert({Disp, Sz}).second) {
      StackSlot Slot;
      Slot.Offset = Disp;
      Slot.Size = Sz;
      Slot.VarId = allocVarId();
      StackSlots.push_back(Slot);
    }
  };

  // Pass 0: collect the instruction address and operand pairs of flag-setting
  // add/sub (adds/subs/cmp/cmn).  The lifter models these as an
  // INT_ADD/INT_SUB for the value plus carry/overflow flag ops
  // (INT_CARRY/INT_SOVF/INT_SBOR).  Operand storage is reused between machine
  // instructions, so both the address and pair must match.  A matching op is a
  // comparison whose result is never a frame address, so it must not seed a
  // stack slot — otherwise a register that once held sp and was reused for
  // data makes `cmp rN,#imm` (subs tmp, rN, #imm) look like a frame
  // access at offset -imm and inflates FrameSize past the real stack (#387:
  // ipcksum's `while(sum>>16)`
  // -> subs tmp, sum, #0x10000 -> a bogus 0x10090-byte frame ->
  // WRITE_UNMAPPED).
  auto VnKey = [](const NdVar &VN) {
    return std::make_pair(VN.Space, VN.Offset);
  };
  std::set<std::tuple<va_t, VnStorage, VnStorage>> FlagArithPairs;
  for (const auto &Blk : Low.Blocks)
    for (const auto &Op : Blk.Ops)
      if ((Op.Opcode == NdOp::INT_CARRY || Op.Opcode == NdOp::INT_SOVF ||
           Op.Opcode == NdOp::INT_SBOR) &&
          Op.NumInputs >= 2) {
        auto A = VnKey(Op.Inputs[0]);
        auto B = VnKey(Op.Inputs[1]);
        FlagArithPairs.insert({Op.Addr, A, B});
        FlagArithPairs.insert({Op.Addr, B, A});
      }

  auto IsTrackableOutput = [](const LowOp &Op) {
    return Op.Output.Size > 0 && (Op.Output.isTemp() || Op.Output.isReg());
  };

  // A function that moves its stack pointer further than a frame may span
  // is refused: no stage follows such a frame, and reading on with a stack
  // pointer nothing tracks prints wrong code.
  auto RefuseFrameBeyondLimit = [](int64_t Bound) {
    throw LowToMedConversionError("Stack frame larger than " +
                                  std::to_string(Bound) +
                                  " bytes is not supported");
  };
  // \p Bits as the signed value of an operand \p Bytes wide: a 32-bit
  // `add esp, -0x80` holds 0xFFFFFF80, which moves the stack by 128 bytes.
  auto AsWideAsItsOperand = [](uint64_t Bits, uint16_t Bytes) {
    if (Bytes == 0 || Bytes >= sizeof(uint64_t))
      return static_cast<int64_t>(Bits);
    const unsigned Shift = 64 - 8 * Bytes;
    return static_cast<int64_t>(Bits << Shift) >> Shift;
  };
  // The constant \p Value holds before Ops[End] of \p Blk, where the block
  // computes one from constants alone.  AArch64 builds a frame size beyond
  // an immediate's reach in a register: `mov x27, #0x10; movk x27, #0x100,
  // lsl #16; sub x20, sp, x27; mov sp, x20`.  \p Budget bounds the
  // definitions followed by the operations the block has.
  std::function<std::optional<uint64_t>(const LowBlock &, size_t, const NdVar &,
                                        size_t &)>
      ConstantBefore = [&](const LowBlock &Blk, size_t End, const NdVar &Value,
                           size_t &Budget) -> std::optional<uint64_t> {
    if (Value.isConst())
      return Value.Offset;
    if (!Value.isReg() && !Value.isTemp())
      return std::nullopt;
    for (size_t I = End; I-- > 0;) {
      const LowOp &Def = Blk.Ops[I];
      if (Def.Opcode == NdOp::CALL || Def.Opcode == NdOp::INDIR_CALL)
        return std::nullopt;
      const NdVar &Out = Def.Output;
      if (!Out.Size || Out.Space != Value.Space ||
          Out.Offset >= Value.Offset + Value.Size ||
          Value.Offset >= Out.Offset + Out.Size)
        continue;
      if (Out.Offset != Value.Offset || Out.Size != Value.Size || !Budget)
        return std::nullopt;
      --Budget;
      return lowScalarConstantResult(Def, [&](const NdVar &Input) {
        return ConstantBefore(Blk, I, Input, Budget);
      });
    }
    return std::nullopt;
  };

  // A frame may lie as far from the entry stack pointer as the stack
  // pointer itself moves by a constant, from kMaxFrameSize up to
  // kMaxStackPointerMove, and kMaxFrameSize beyond: Go's reflect call
  // trampolines reserve 16 MiB (runtime.call16777216, which also pushes) up
  // to 1 GiB and copy their arguments to its bottom through registers.  Any
  // other function keeps kMaxFrameSize, past which a register that once held a
  // frame address holds data.
  FrameBound = limits::kMaxFrameSize;
  for (const auto &Blk : Low.Blocks)
    for (size_t K = 0; K < Blk.Ops.size(); ++K) {
      const LowOp &Op = Blk.Ops[K];
      if ((Op.Opcode != NdOp::INT_ADD && Op.Opcode != NdOp::INT_SUB) ||
          Op.NumInputs < 2 ||
          FlagArithPairs.count(
              {Op.Addr, VnKey(Op.Inputs[0]), VnKey(Op.Inputs[1])}))
        continue;
      for (uint8_t I = 0; I < 2; ++I) {
        const NdVar &By = Op.Inputs[1 - I];
        if ((Op.Opcode == NdOp::INT_SUB && I != 0) ||
            !IsImplicitFrameBase(Op.Inputs[I]))
          continue;
        size_t Budget = Blk.Ops.size();
        const std::optional<uint64_t> Moved =
            ConstantBefore(Blk, K, By, Budget);
        if (!Moved)
          continue;
        const int64_t Move =
            AsWideAsItsOperand(*Moved, By.isConst() ? Op.Output.Size : By.Size);
        if (Move == std::numeric_limits<int64_t>::min() ||
            (Move < 0 ? -Move : Move) > limits::kMaxStackPointerMove)
          RefuseFrameBeyondLimit(limits::kMaxStackPointerMove);
        const int64_t Distance = Move < 0 ? -Move : Move;
        if (Distance >= limits::kMaxFrameSize)
          FrameBound = std::max(FrameBound, Distance + limits::kMaxFrameSize);
      }
    }

  // An unknown write, including a load into SP, kills the association.
  // A subsequent reference to SP does not start a new entry stack.
  auto Transfer = [&](const LowBlock &Blk, FrameState &AddrMap, bool Collect) {
    std::set<VnStorage> FrameDefsInBlock;
    auto ClearOutput = [&](const LowOp &Op) {
      if (IsTrackableOutput(Op)) {
        AddrMap.erase(VnKey(Op.Output));
        FrameDefsInBlock.erase(VnKey(Op.Output));
      }
    };
    auto FrameOffset = [&](const NdVar &VN, StackOffsetRange &Offset) {
      auto It = AddrMap.find(VnKey(VN));
      if (It == AddrMap.end())
        return false;
      Offset = It->second;
      return true;
    };
    // A stack update reserves space below entry, but restoring SP does
    // not access a word at the restored address. A load/store there still
    // contributes its actual width. A pop may copy the updated cursor out
    // of an instruction temporary rather than writing SP directly.
    auto Note = [&](StackOffsetRange R, uint16_t Width, const LowOp *Def) {
      if (!Collect)
        return;
      bool Cursor = Def && IsImplicitFrameBase(Def->Output);
      if (Def && Def->Output.isTemp() && Def != &Blk.Ops.back()) {
        const LowOp &Next = Def[1];
        Cursor = Next.Addr == Def->Addr && Next.Opcode == NdOp::COPY &&
                 Next.NumInputs == 1 && IsImplicitFrameBase(Next.Output) &&
                 Next.Inputs[0].Size == Def->Output.Size &&
                 VnKey(Next.Inputs[0]) == VnKey(Def->Output);
      }
      const auto Reserve = [&](int64_t Offset) {
        if (!Cursor)
          AddSlot(Offset, Width);
        else if (Offset < 0)
          AddSlot(Offset, std::min<int64_t>(Width, -Offset));
      };
      if (R.Lo != kNoLowerBound)
        Reserve(R.Lo);
      if (R.Hi != kNoUpperBound && R.Hi != R.Lo)
        Reserve(R.Hi);
    };
    auto ForgetScratch = [&] {
      for (auto It = AddrMap.lower_bound({VnodeSpace::TEMP, 0});
           It != AddrMap.end() && It->first.first == VnodeSpace::TEMP;) {
        if (Low.isFunctionTemporaryByte(It->first.second)) {
          ++It;
        } else {
          FrameDefsInBlock.erase(It->first);
          It = AddrMap.erase(It);
        }
      }
    };
    va_t Instruction = InvalidVA;
    for (const auto &Op : Blk.Ops) {
      if (Op.Addr != Instruction) {
        ForgetScratch();
        Instruction = Op.Addr;
      }
      // Refine a frame-derived address at its actual use site.  Address
      // operands are scratch storage and may be redefined later in the same
      // function, so a post-pass lookup in the final AddrMap state loses the
      // data width (or, worse, attributes it to the wrong displacement).
      if (Collect && (Op.Opcode == NdOp::LOAD || Op.Opcode == NdOp::STORE) &&
          Op.NumInputs >= 1 &&
          Op.MemoryAddressSpace == NdMemoryAddressSpace::Default) {
        StackOffsetRange Offset;
        if (FrameOffset(Op.Inputs[0], Offset)) {
          uint16_t DataSz = 0;
          if (Op.Opcode == NdOp::LOAD)
            DataSz = Op.Output.Size;
          else if (Op.NumInputs >= 2)
            DataSz = Op.Inputs[1].Size;
          if (DataSz > 0)
            Note(Offset, DataSz, nullptr);
        }
      }

      if (Op.Opcode == NdOp::INT_ADD || Op.Opcode == NdOp::INT_SUB) {
        // A flag-setting compare (matching carry/overflow flag ops on the same
        // operands) is a comparison value, never a stack address, so it must
        // not seed a slot.  Clearing its output is essential when the
        // comparison reuses an operand slot that previously held a
        // frame-derived value.
        if (Op.NumInputs >= 2 &&
            FlagArithPairs.count(
                {Op.Addr, VnKey(Op.Inputs[0]), VnKey(Op.Inputs[1])})) {
          ClearOutput(Op);
          continue;
        }

        bool Propagated = false;
        for (uint8_t I = 0; I < Op.NumInputs; ++I) {
          // `constant - frame` is not an address derived from the frame.
          if (Op.Opcode == NdOp::INT_SUB && I != 0)
            continue;

          uint8_t Other = 1 - I;
          if (Other >= Op.NumInputs)
            continue;
          // The displacement: a constant operand, or a constant the block
          // computed into the other register from the stack pointer, which
          // moves it as an immediate does. Go's arm64 code builds a frame
          // size beyond an immediate's reach so (`mov x27, #0x10d0;
          // sub x20, sp, x27; mov sp, x20`), and GCC's does too.
          const NdVar &By = Op.Inputs[Other];
          std::optional<uint64_t> Constant;
          if (By.isConst()) {
            Constant = By.Offset;
          } else if (IsImplicitFrameBase(Op.Inputs[I])) {
            size_t Budget = Blk.Ops.size();
            Constant = ConstantBefore(
                Blk, static_cast<size_t>(&Op - Blk.Ops.data()), By, Budget);
          }
          if (!Constant)
            continue;

          StackOffsetRange Base;
          if (!FrameOffset(Op.Inputs[I], Base))
            continue;

          // Address arithmetic wraps at the operation's result width. A
          // 32-bit SP plus 0xfffffff0 allocates sixteen bytes in its frame.
          int64_t Disp = AsWideAsItsOperand(
              *Constant, By.isConst() ? Op.Output.Size : By.Size);
          if (Op.Opcode == NdOp::INT_SUB && I == 0) {
            if (Disp == std::numeric_limits<int64_t>::min())
              continue;
            Disp = -Disp;
          }

          // Finite inputs already lie in [-FrameBound, FrameBound].
          // Check the adjustment first so even a full-width immediate
          // cannot overflow while shifting the endpoints. A register used
          // again for unrelated arithmetic is no longer a frame address.
          if (Disp > 2 * FrameBound || Disp < -2 * FrameBound) {
            if (IsImplicitFrameBase(Op.Inputs[I]))
              RefuseFrameBeyondLimit(FrameBound);
            continue;
          }
          const StackOffsetRange Total = Base.shifted(Disp);
          if ((Total.Lo != kNoLowerBound &&
               (Total.Lo < -FrameBound || Total.Lo > FrameBound)) ||
              (Total.Hi != kNoUpperBound &&
               (Total.Hi < -FrameBound || Total.Hi > FrameBound))) {
            if (IsImplicitFrameBase(Op.Inputs[I]))
              RefuseFrameBeyondLimit(FrameBound);
            continue;
          }

          // Snapshotting Base above must precede this clear: address updates
          // are commonly in-place (`sp = sp - imm`), so output and frame input
          // may be the same operand.
          ClearOutput(Op);
          if (IsTrackableOutput(Op)) {
            AddrMap[VnKey(Op.Output)] = Total;
            FrameDefsInBlock.insert(VnKey(Op.Output));
          }

          Note(Total, Op.Output.Size > 0 ? Op.Output.Size : 8, &Op);
          Propagated = true;
          break;
        }

        // A frame address may carry a runtime index before a later constant
        // displacement, as in x86-64 red-zone accesses `rsp + index - size`.
        // The dynamic term cannot define a concrete slot yet, but the result
        // is still frame-derived.  Preserve its known base so the following
        // constant adjustment can establish a conservative stack bound.
        if (!Propagated && Op.NumInputs >= 2) {
          for (uint8_t I = 0; I < Op.NumInputs; ++I) {
            if (Op.Opcode == NdOp::INT_SUB && I != 0)
              continue;
            uint8_t Other = 1 - I;
            if (Other >= Op.NumInputs || Op.Inputs[Other].isConst())
              continue;
            if (!IsImplicitFrameBase(Op.Inputs[I]) &&
                !FrameDefsInBlock.count(VnKey(Op.Inputs[I])))
              continue;
            StackOffsetRange Base;
            if (!FrameOffset(Op.Inputs[I], Base))
              continue;
            ClearOutput(Op);
            if (IsTrackableOutput(Op)) {
              AddrMap[VnKey(Op.Output)] = Base;
              FrameDefsInBlock.insert(VnKey(Op.Output));
            }
            Propagated = true;
            break;
          }
        }
        if (!Propagated)
          ClearOutput(Op);
      }
      // These operations retain the numeric address while changing storage or
      // width.  SUBBYTES only preserves an address when selecting byte zero.
      else if ((Op.Opcode == NdOp::COPY || Op.Opcode == NdOp::INT_ZEXT ||
                Op.Opcode == NdOp::INT_SEXT || Op.Opcode == NdOp::SUBBYTES) &&
               Op.NumInputs >= 1) {
        bool ZeroSubpiece = Op.Opcode != NdOp::SUBBYTES ||
                            (Op.NumInputs >= 2 && Op.Inputs[1].isConst() &&
                             Op.Inputs[1].Offset == 0);
        StackOffsetRange Offset;
        bool Propagated = ZeroSubpiece && IsTrackableOutput(Op) &&
                          FrameOffset(Op.Inputs[0], Offset);
        ClearOutput(Op);
        if (Propagated) {
          AddrMap[VnKey(Op.Output)] = Offset;
          FrameDefsInBlock.insert(VnKey(Op.Output));
        }
      } else if (Op.Opcode == NdOp::INT_AND && Op.NumInputs >= 2) {
        int64_t Slop = 0;
        StackOffsetRange Base;
        bool FrameAlign = false;
        for (uint8_t I = 0; I < 2; ++I) {
          const NdVar &Mask = Op.Inputs[1 - I];
          if (!stackAlignMaskSlop(Mask, Slop))
            continue;
          if (!FrameOffset(Op.Inputs[I], Base))
            continue;
          FrameAlign = true;
          break;
        }
        ClearOutput(Op);
        if (FrameAlign && Slop > 0) {
          // Alignment may consume any amount from zero through Slop.
          StackOffsetRange Aligned = Base;
          if (Aligned.Lo != kNoLowerBound)
            Aligned.Lo -= Slop;
          if (Aligned.Lo == kNoLowerBound || Aligned.Lo >= -FrameBound) {
            if (IsTrackableOutput(Op)) {
              AddrMap[VnKey(Op.Output)] = Aligned;
              FrameDefsInBlock.insert(VnKey(Op.Output));
            }
            Note(Aligned, Op.Output.Size > 0 ? Op.Output.Size : 8, &Op);
          }
        }
      } else {
        if (Op.Opcode == NdOp::CALL || Op.Opcode == NdOp::INDIR_CALL) {
          if (auto Pop = CallPops.find(&Op); Pop != CallPops.end()) {
            auto SP = AddrMap.find({VnodeSpace::REG, TRI.StackPointer});
            if (SP != AddrMap.end()) {
              SP->second = SP->second.shifted(Pop->second);
              if ((SP->second.Hi != kNoUpperBound &&
                   SP->second.Hi > FrameBound) ||
                  (SP->second.Lo != kNoLowerBound &&
                   SP->second.Lo > FrameBound))
                RefuseFrameBeyondLimit(FrameBound);
            }
          }
          for (auto It = AddrMap.begin(); It != AddrMap.end();) {
            const auto &[Space, Reg] = It->first;
            if (Space == VnodeSpace::REG && !TRI.isStackPointer(Reg) &&
                !TRI.isCallPreserved(Reg, TRI.addressRegisterBytes(),
                                     TargetFormat)) {
              FrameDefsInBlock.erase(It->first);
              It = AddrMap.erase(It);
            } else {
              ++It;
            }
          }
        }
        ClearOutput(Op);
      }
    }
    if (!Collect)
      ForgetScratch();
  };

  visitFrameStates(Low, TRI.StackPointer, Transfer);

  if (TargetArch == Arch::AArch64 &&
      std::any_of(Low.Blocks.begin(), Low.Blocks.end(), [](const auto &Block) {
        return std::any_of(Block.Ops.begin(), Block.Ops.end(),
                           [](const LowOp &Op) {
                             return lowAArch64AddressMemoryShapeIsValid(Op) ||
                                    lowAArch64WritebackMemoryShapeIsValid(Op);
                           });
      })) {
    // Raw memory operands retain a base, not a precomputed access address.
    // Reuse the must-analysis at the exact use rather than the footprint's
    // may-ranges, which do not prove one displacement at a join.
    const auto Frame = analyzeSourceStackFrame(Low, TargetArch);
    // A frame past the analysis's bounds adds no slot: the raw operands keep
    // their own address arithmetic. A rebuilt arm64e image needs every one.
    if (!Frame.Error.empty() &&
        (!Frame.BudgetExceeded || (Image && Image->isArm64e())))
      throw LowToMedConversionError(Frame.Error);
    for (const auto &Access : Frame.Accesses)
      if (Access.OriginalWord) {
        // A nominal frame footprint does not prove the original checked
        // address or its call-stack ABI. Keep analysis available without an
        // image, but never silently drop stack arguments in a rebuilt image.
        if (Image && Image->isArm64e())
          throw LowToMedConversionError(kAddressMemorySPUnsupported);
        AddSlot(Access.Offset, Access.Bytes);
      }
  }

  std::sort(StackSlots.begin(), StackSlots.end(),
            [](const auto &A, const auto &B) { return A.Offset < B.Offset; });
}

} // namespace neverd
