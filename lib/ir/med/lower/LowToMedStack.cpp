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

#include "../X86/X64ArgumentPushes.h"

#include "neverd/Limits.h"
#include "neverd/ir/SourceStackFrame.h"
#include "neverd/ir/TargetRegInfo.h"
#include "neverd/ir/low/LowIntrinsicEffects.h"
#include "neverd/ir/low/LowScalarConstant.h"
#include "neverd/ir/med/LowToMed.h"
#include "neverd/ir/med/LowToMedError.h"
#include "neverd/loader/BinaryImage.h"

#include <algorithm>
#include <functional>
#include <limits>
#include <map>
#include <optional>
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
  const uint64_t Align = static_cast<uint64_t>(-S);
  if (Align < 8 || Align > 256 || (Align & (Align - 1)) != 0)
    return false;
  Slop = static_cast<int64_t>(Align - 1);
  return true;
}

} // namespace

void LowToMedConverter::analyzeStack(const LowFunc &Low,
                                     const X64ArgumentPushes &Pushes) {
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
  // data (flow-insensitive AddrMap never
  // invalidates) makes `cmp rN,#imm` (subs tmp, rN, #imm) look like a frame
  // access at offset -imm and inflates FrameSize past the real stack (#387:
  // ipcksum's `while(sum>>16)`
  // -> subs tmp, sum, #0x10000 -> a bogus 0x10090-byte frame ->
  // WRITE_UNMAPPED).
  auto VnKey = [](const NdVar &VN) {
    return std::make_pair(VN.Space, VN.Offset);
  };
  using VnStorage = std::pair<VnodeSpace, uint64_t>;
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

  // Pass 1: track which temp/register operands are frame_reg +/- const.  A
  // definition kills an old association unless its opcode is one of the
  // address-preserving forms handled below.  Operand storage is routinely
  // reused for unrelated data, so retaining an association across an
  // arbitrary redef is unsound even when the resulting phantom displacement
  // happens to be below kMaxFrameSize.
  std::map<std::pair<VnodeSpace, uint64_t>, int64_t> AddrMap;
  std::set<std::pair<VnodeSpace, uint64_t>> FrameDefsInBlock;
  auto IsTrackableOutput = [](const LowOp &Op) {
    return Op.Output.Size > 0 && (Op.Output.isTemp() || Op.Output.isReg());
  };
  auto ClearOutput = [&](const LowOp &Op) {
    if (IsTrackableOutput(Op)) {
      AddrMap.erase(VnKey(Op.Output));
      FrameDefsInBlock.erase(VnKey(Op.Output));
    }
  };
  auto FrameOffset = [&](const NdVar &VN, int64_t &Offset) {
    auto It = AddrMap.find(VnKey(VN));
    if (It != AddrMap.end()) {
      Offset = It->second;
      return true;
    }
    if (IsImplicitFrameBase(VN)) {
      Offset = 0;
      return true;
    }
    return false;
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

  std::vector<LowOp> Pushed;
  for (const auto &Blk : Low.Blocks) {
    FrameDefsInBlock.clear();
    for (const auto &Op : Pushes.frameOps(Blk, Pushed)) {
      // Refine a frame-derived address at its actual use site.  Address
      // operands are scratch storage and may be redefined later in the same
      // function, so a post-pass lookup in the final AddrMap state loses the
      // data width (or, worse, attributes it to the wrong displacement).
      if ((Op.Opcode == NdOp::LOAD || Op.Opcode == NdOp::STORE) &&
          Op.NumInputs >= 1 &&
          Op.MemoryAddressSpace == NdMemoryAddressSpace::Default) {
        int64_t Offset = 0;
        if (FrameOffset(Op.Inputs[0], Offset)) {
          uint16_t DataSz = 0;
          if (Op.Opcode == NdOp::LOAD)
            DataSz = Op.Output.Size;
          else if (Op.NumInputs >= 2)
            DataSz = Op.Inputs[1].Size;
          if (DataSz > 0)
            AddSlot(Offset, DataSz);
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

          int64_t Base = 0;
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

          if ((Disp > 0 && Base > std::numeric_limits<int64_t>::max() - Disp) ||
              (Disp < 0 && Base < std::numeric_limits<int64_t>::min() - Disp))
            continue;
          int64_t Total = Base + Disp;

          // A genuine frame-slot offset is bounded by the maximum frame size.
          // A |Total| beyond it means the "frame" input was a stale
          // (space,offset)-keyed association on a register that once held sp
          // but is now reused for data -- e.g. a TEA/hash kernel's `sum +=
          // 0x9E3779B9` on such a register looks like frame arithmetic at a
          // ~1.5 GB offset.  Don't seed that bogus slot (computeFrameSize would
          // only drop it later with a warning), and erase the stale association
          // so the data value doesn't cascade into further phantom frame
          // arithmetic.  The bound is far above any real frame (even large
          // vectorized kernels stay in the KB range), so legitimate frame
          // associations are untouched (#387a residual: the COPY-only clear
          // missed non-COPY data redefinitions of a reused EA-scratch temp).
          if (Total > FrameBound || Total < -FrameBound) {
            // From the stack pointer itself this is no stale association:
            // the function moves or addresses its stack further than a frame
            // may span, as Go's reflect call trampolines do with frames of
            // 16 MiB to 1 GiB.  No stage follows such a frame, and reading on
            // with a stack pointer nothing tracks prints wrong code.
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

          AddSlot(Total, Op.Output.Size > 0 ? Op.Output.Size : 8);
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
            int64_t Base = 0;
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
        int64_t Offset = 0;
        bool Propagated = ZeroSubpiece && IsTrackableOutput(Op) &&
                          FrameOffset(Op.Inputs[0], Offset);
        ClearOutput(Op);
        if (Propagated) {
          AddrMap[VnKey(Op.Output)] = Offset;
          FrameDefsInBlock.insert(VnKey(Op.Output));
        }
      } else if (Op.Opcode == NdOp::INT_AND && Op.NumInputs >= 2) {
        int64_t Slop = 0;
        int64_t Base = 0;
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
        if (FrameAlign && Slop > 0 &&
            Base >= std::numeric_limits<int64_t>::min() + Slop) {
          const int64_t Aligned = Base - Slop;
          if (Aligned >= -FrameBound && Aligned <= FrameBound) {
            if (IsTrackableOutput(Op)) {
              AddrMap[VnKey(Op.Output)] = Aligned;
              FrameDefsInBlock.insert(VnKey(Op.Output));
            }
            AddSlot(Aligned, Op.Output.Size > 0 ? Op.Output.Size : 8);
          }
        }
      } else
        ClearOutput(Op);
    }
  }

  if (TargetArch == Arch::AArch64 &&
      std::any_of(Low.Blocks.begin(), Low.Blocks.end(), [](const auto &Block) {
        return std::any_of(Block.Ops.begin(), Block.Ops.end(),
                           [](const LowOp &Op) {
                             return lowAArch64AddressMemoryShapeIsValid(Op) ||
                                    lowAArch64WritebackMemoryShapeIsValid(Op);
                           });
      })) {
    // Raw memory operands retain a base, not a precomputed access address.
    // Reuse the must-analysis at the exact use rather than the flow-insensitive
    // address map above, which cannot establish joins or temporary lifetimes.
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
