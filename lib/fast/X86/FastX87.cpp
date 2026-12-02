//===- FastX87.cpp - The x87 register stack in the order of control ------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// x87's registers form a stack: an instruction names a register by where it
/// lies from the top, and pushes and pops move the top. The lifter names each
/// by the slot it lies in, counting the top in the order it lifts the
/// instructions, which is the order of the walk, not of control. This moves
/// every instruction's names to the slots of the order control reaches it in.
///
/// The top starts at one, so that a value pushed on the empty stack lies in
/// ST0's slot: the register the convention returns a floating value in, and
/// in which a call leaves the floating value it returns. It changes by what
/// each instruction pushes and pops, and by one for a call of a function
/// that returns a value on the stack: one known to, or one after which the
/// instructions that follow read or pop more than the empty stack holds.
/// Where paths meet the stack must hold as many values on each; a call is
/// made with the stack empty, as the convention has it; no instruction reads
/// a register the stack does not hold, pops more than it holds or pushes a
/// ninth value; and the function leaves with the stack empty or holding its
/// result. Otherwise the function is left out, and the reason says where.
/// So is one that uses the MMX registers, which name x87's registers
/// themselves, not their places from the top.
///
//===----------------------------------------------------------------------===//

#include "../FastExplore.h"
#include "../FastGraph.h"
#include "../FastRegisters.h"
#include "../FastSummary.h"

#include "neverd/fast/Limits.h"
#include "neverd/ir/intrinsics/Intrinsics.h"
#include "neverd/lift/X86/X86Regs.h"

#include "llvm/ADT/STLExtras.h"
#include "llvm/ADT/SmallVector.h"
#include "llvm/ADT/StringExtras.h"

#include <algorithm>
#include <string>
#include <vector>

using namespace neverd;
using namespace neverd::fast;

namespace {

/// The top of the empty stack, so that a value pushed on it lies in ST0.
constexpr int EmptyTop = 1;
/// The registers of the stack.
constexpr int StackRegisters = 8;

std::string hex(va_t Address) { return "0x" + llvm::utohexstr(Address); }

std::string values(int Count) {
  return std::to_string(Count) + (Count == 1 ? " value" : " values");
}

/// The register of the stack \p Var names, or -1 where it names none.
int stackRegister(const NdVar &Var) {
  if (!Var.isReg() || Var.Offset < x86reg::ST0 ||
      Var.Offset >= x86reg::ST0 + StackRegisters * x86reg::FPURegStride)
    return -1;
  return static_cast<int>((Var.Offset - x86reg::ST0) / x86reg::FPURegStride);
}

/// Moves the register stack's names in \p Var by \p By slots.
void shift(NdVar &Var, unsigned By) {
  const int Slot = stackRegister(Var);
  if (Slot < 0)
    return;
  const uint64_t Within = (Var.Offset - x86reg::ST0) % x86reg::FPURegStride;
  Var.Offset = x86reg::ST0 +
               ((Slot + By) & (StackRegisters - 1)) * x86reg::FPURegStride +
               Within;
}

/// What an instruction does with the register stack.
struct StackUse {
  /// The deepest place from the top, where the instruction starts, that it
  /// reads before writing it, or -1 where it reads none.
  int Deepest = -1;
  /// The values it pops, less those it pushes.
  int Pops = 0;
  /// It empties the stack, as FNINIT does.
  bool Empties = false;
  /// It names part of a register, as an MMX instruction names the register
  /// whose low 64 bits the MMX register is: by the register, not by where
  /// it lies from the top.
  bool Partial = false;
};

StackUse stackUse(const ExploredFunction &Function,
                  const ExploredInstruction &Insn) {
  StackUse Use;
  constexpr int Half = StackRegisters / 2;
  Use.Pops =
      ((Insn.StackOut - Insn.StackIn + Half) & (StackRegisters - 1)) - Half;
  // The places it wrote, of which a read is of its own value.
  unsigned Written = 0;
  const auto Place = [&](const NdVar &Var) {
    const int Slot = stackRegister(Var);
    if (Slot < 0)
      return -1;
    if (Var.Size != x86reg::FPURegSize ||
        (Var.Offset - x86reg::ST0) % x86reg::FPURegStride != 0)
      Use.Partial = true;
    return (Slot - Insn.StackIn) & (StackRegisters - 1);
  };
  for (uint32_t K = Insn.First; K != Insn.First + Insn.Count; ++K) {
    const LowOp &Op = Function.Ops[K];
    if (Op.Opcode == NdOp::INTRINSIC && Op.NumInputs &&
        Op.Inputs[0].isConst() &&
        static_cast<Intrinsic>(Op.Inputs[0].Offset) == Intrinsic::X87Fninit)
      Use.Empties = true;
    for (uint8_t Input = 0; Input < Op.NumInputs; ++Input)
      if (const int At = Place(Op.Inputs[Input]);
          At >= 0 && !((Written >> At) & 1))
        Use.Deepest = std::max(Use.Deepest, At);
    if (const int At = Place(Op.Output); At >= 0)
      Written |= 1u << At;
  }
  return Use;
}

/// The values a call that nothing says returns on the stack leaves there,
/// the stack being empty where it is made: one where the instructions that
/// follow it on some path, up to the next that calls or leaves, read or pop
/// more than the empty stack holds, as they do after a call of a function
/// that returns a floating value; otherwise none. \p Seen marks the blocks
/// followed with \p Stamp.
int leftByCall(const ExploredFunction &Function, const FunctionGraph &Graph,
               uint32_t From, uint32_t Call, std::vector<uint32_t> &Seen,
               uint32_t Stamp) {
  struct Path {
    uint32_t Block, First;
    int Holds;
  };
  llvm::SmallVector<Path, 8> Paths{{From, Call + 1, 0}};
  Seen[From] = Stamp;
  unsigned Followed = 0;
  while (!Paths.empty()) {
    auto [Id, First, Holds] = Paths.pop_back_val();
    const Block &B = Graph.Blocks[Id];
    // A path ends where the next call is made, where the function leaves,
    // and where the stack is emptied or named otherwise.
    bool Ends = false;
    for (uint32_t I = First; I != B.First + B.Count && !Ends; ++I) {
      const ExploredInstruction &Insn = Function.Instructions[I];
      Ends = Insn.Calls || Insn.LeavesFunction || Insn.FallsIntoEntry;
      if (Ends)
        break;
      const StackUse Use = stackUse(Function, Insn);
      Ends = Use.Empties || Use.Partial;
      if (Ends)
        break;
      if (Use.Deepest >= Holds || Use.Pops > Holds)
        return 1;
      Holds -= Use.Pops;
      Ends = Insn.Leaves == Transfer::Return;
    }
    if (Ends)
      continue;
    const auto Follow = [&](uint32_t Next) {
      if (Next == NoBlock || Seen[Next] == Stamp ||
          Followed == fast::limits::kMaxStackResultBlocks)
        return;
      Seen[Next] = Stamp;
      ++Followed;
      Paths.push_back({Next, Graph.Blocks[Next].First, Holds});
    };
    Follow(B.Taken);
    Follow(B.Next);
    for (uint32_t K = B.FirstCase; K != B.FirstCase + B.CaseCount; ++K)
      Follow(Graph.Cases[K]);
  }
  return 0;
}

/// The slot an import is bound to that the call in \p Ops goes through,
/// where it reads one: the address the jump's own load reads.
va_t callSlot(llvm::ArrayRef<LowOp> Ops) {
  for (const LowOp &Call : Ops) {
    if (Call.Opcode != NdOp::INDIR_CALL || Call.NumInputs < 1)
      continue;
    if (Call.Inputs[0].isConst())
      return Call.Inputs[0].Offset;
    for (const LowOp &Load : Ops)
      if (Load.Opcode == NdOp::LOAD && Load.Output == Call.Inputs[0] &&
          Load.NumInputs == 1 && Load.Inputs[0].isConst())
        return Load.Inputs[0].Offset;
  }
  return InvalidVA;
}

} // namespace

std::string neverd::fast::x87StackName(unsigned Slot) {
  return "st" + std::to_string((EmptyTop - 1 - static_cast<int>(Slot)) &
                               (StackRegisters - 1));
}

bool neverd::fast::rebaseX87Stack(ExploredFunction &Function,
                                  const FunctionGraph &Graph,
                                  const CallFacts *Facts, bool &ReturnsOnStack,
                                  std::string &Why) {
  ReturnsOnStack = false;
  // Whether what the instruction calls, or jumps to as a call, returns a
  // value on the stack.
  const auto Pushes = [&](const ExploredInstruction &Insn) {
    if (!Facts)
      return false;
    if (Insn.Target != InvalidVA)
      return Facts->StackResults.count(Insn.Target) != 0;
    const va_t Slot = callSlot(
        llvm::ArrayRef<LowOp>(Function.Ops).slice(Insn.First, Insn.Count));
    return Slot != InvalidVA && Facts->SlotStackResults.count(Slot) != 0;
  };
  // Where no instruction names a register of the stack, only calls change
  // what it holds: nothing, where none is of a function that returns a
  // value on it.
  const bool Named = Function.UsesUnfollowed;
  if (!Named && (!Facts || (Facts->StackResults.empty() &&
                            Facts->SlotStackResults.empty())))
    return true;
  if (!Named && llvm::none_of(Function.Instructions,
                              [&](const ExploredInstruction &Insn) {
                                return (Insn.Calls || Insn.LeavesFunction ||
                                        Insn.FallsIntoEntry) &&
                                       Pushes(Insn);
                              }))
    return true;
  // The values the stack holds where each block starts, or -1 where no
  // path has reached it yet.
  std::vector<int8_t> Start(Graph.Blocks.size(), -1);
  // The blocks leftByCall followed, for each call it looked past.
  std::vector<uint32_t> Seen(Named ? Graph.Blocks.size() : 0, 0);
  uint32_t Stamp = 0;
  // How the function leaves: -1 not yet, then the values it leaves with.
  int Leaves = -1;
  const auto Leave = [&](int Holds, va_t At) {
    if (Leaves >= 0 && Leaves != Holds) {
      Why = "it leaves with the x87 stack holding " + values(Holds) + " at " +
            hex(At) + " and " + std::to_string(Leaves) + " elsewhere";
      return false;
    }
    Leaves = Holds;
    return true;
  };
  const auto Holding = [](int Holds) {
    return Holds ? "only " + values(Holds) : std::string("nothing");
  };
  for (uint32_t Id : Graph.Order) {
    const Block &B = Graph.Blocks[Id];
    if (Start[Id] < 0) {
      // A block paths start at: the entry, or where unwinding enters, both
      // with the stack empty.
      if (Id != Graph.Entry && !B.ExceptionEntry)
        continue;
      Start[Id] = 0;
    }
    int Holds = Start[Id];
    for (uint32_t I = B.First; I != B.First + B.Count; ++I) {
      ExploredInstruction &Insn = Function.Instructions[I];
      const StackUse Use = Named ? stackUse(Function, Insn) : StackUse();
      if (Use.Partial) {
        Why = "it uses the MMX registers, which are x87's, at " +
              hex(Insn.Address);
        return false;
      }
      // An empty register read, or the stack popped past its bottom or
      // pushed past its eight registers, is no value the text could show.
      if (Use.Deepest >= Holds) {
        Why = "it reads the x87 register stack where it holds " +
              Holding(Holds) + ", at " + hex(Insn.Address);
        return false;
      }
      const int After = Use.Empties ? 0 : Holds - Use.Pops;
      if (After < 0) {
        Why = "it pops the x87 register stack where it holds " +
              Holding(Holds) + ", at " + hex(Insn.Address);
        return false;
      }
      if (After > StackRegisters) {
        Why = "it pushes a ninth value on the x87 register stack, at " +
              hex(Insn.Address);
        return false;
      }
      // The names the instruction's operations give, moved to this top,
      // where they give any, and the top they name from with them.
      if (Named)
        if (const unsigned By =
                ((EmptyTop - Holds) - Insn.StackIn) & (StackRegisters - 1)) {
          for (uint32_t K = Insn.First; K != Insn.First + Insn.Count; ++K) {
            LowOp &Op = Function.Ops[K];
            shift(Op.Output, By);
            for (uint8_t Input = 0; Input < Op.NumInputs; ++Input)
              shift(Op.Inputs[Input], By);
          }
          Insn.StackIn = (Insn.StackIn + By) & (StackRegisters - 1);
          Insn.StackOut = (Insn.StackOut + By) & (StackRegisters - 1);
        }
      const bool Calls =
          Insn.Calls || Insn.LeavesFunction || Insn.FallsIntoEntry;
      if (Calls && Holds != 0) {
        Why = "the x87 stack holds " + values(Holds) + " at the call at " +
              hex(Insn.Address);
        return false;
      }
      Holds = After;
      if (Calls && Pushes(Insn))
        ++Holds;
      else if (Named && Insn.Calls && !Insn.LeavesFunction)
        Holds += leftByCall(Function, Graph, Id, I, Seen, ++Stamp);
      // Where the function leaves: a return, or a jump or a run into
      // another function, which returns for it.
      if ((Insn.Leaves == Transfer::Return ||
           (Insn.Leaves == Transfer::Jump && Insn.LeavesFunction) ||
           Insn.FallsIntoEntry) &&
          !Leave(Holds, Insn.Address))
        return false;
    }
    const auto Reach = [&](uint32_t Next) {
      if (Next == NoBlock)
        return true;
      if (Start[Next] < 0) {
        Start[Next] = static_cast<int8_t>(Holds);
        return true;
      }
      if (Start[Next] == Holds)
        return true;
      Why = "the x87 stack holds " + std::to_string(Start[Next]) + " and " +
            std::to_string(Holds) + " values where paths meet at " +
            hex(Function.Instructions[Graph.Blocks[Next].First].Address);
      return false;
    };
    if (!Reach(B.Taken) || !Reach(B.Next))
      return false;
    for (uint32_t K = B.FirstCase; K != B.FirstCase + B.CaseCount; ++K)
      if (!Reach(Graph.Cases[K]))
        return false;
  }
  if (Leaves > 1) {
    Why = "it leaves with the x87 stack holding " + values(Leaves);
    return false;
  }
  ReturnsOnStack = Leaves == 1;
  return true;
}
