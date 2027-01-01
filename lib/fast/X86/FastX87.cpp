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
/// Where paths meet the stack must hold as many values on each. A call
/// normally sees an empty stack. A direct call can instead pass one value
/// to a proven consumer on 32-bit Windows. No instruction reads
/// a register the stack does not hold, pops more than it holds or pushes a
/// ninth value; and the function leaves with the stack empty or holding its
/// result. Otherwise the function is left out, and the reason says where.
/// So is one that uses the MMX registers, which name x87's registers
/// themselves, not their places from the top.
///
//===----------------------------------------------------------------------===//

#include "../FastExplore.h"
#include "../FastGraph.h"
#include "../FastKeys.h"
#include "../FastOperation.h"
#include "../FastRegisters.h"
#include "../FastSummary.h"
#include "FastX86Gaps.h"

#include "neverd/fast/Limits.h"
#include "neverd/ir/X86/X87Context.h"
#include "neverd/ir/X86/X87MMX.h"
#include "neverd/ir/intrinsics/Intrinsics.h"
#include "neverd/ir/low/LowIR.h"
#include "neverd/lift/X86/X86Regs.h"
#include "neverd/loader/ReadOnlyBytes.h"

#include "llvm/ADT/STLExtras.h"
#include "llvm/ADT/SmallVector.h"
#include "llvm/ADT/StringExtras.h"
#include "llvm/Support/MathExtras.h"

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
int stackRegister(const WalkVar &Var) {
  if (!Var.isReg() || Var.Offset < x86reg::ST0 ||
      Var.Offset >= x86reg::ST0 + StackRegisters * x86reg::FPURegStride)
    return -1;
  return static_cast<int>((Var.Offset - x86reg::ST0) / x86reg::FPURegStride);
}

/// Moves the register stack's names in \p Var by \p By slots.
void shift(WalkVar &Var, unsigned By) {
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
  // FNINIT empties the stack without naming any of its registers, and
  // FINCSTP moves its top.
  if (!Insn.Intrinsic &&
      (!Function.UsesUnfollowed ||
       (!Insn.NamesUnfollowed && Insn.StackIn == Insn.StackOut)))
    return Use;
  constexpr int Half = StackRegisters / 2;
  Use.Pops =
      ((Insn.StackOut - Insn.StackIn + Half) & (StackRegisters - 1)) - Half;
  // The places it wrote, of which a read is of its own value.
  unsigned Written = 0;
  const auto Place = [&](const WalkVar &Var) {
    const int Slot = stackRegister(Var);
    if (Slot < 0)
      return -1;
    if (Var.Size != x86reg::FPURegSize ||
        (Var.Offset - x86reg::ST0) % x86reg::FPURegStride != 0)
      Use.Partial = true;
    return (Slot - Insn.StackIn) & (StackRegisters - 1);
  };
  for (const WalkOp &Op : Function.Ops[Insn]) {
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
template <typename ConsumesInput>
int leftByCall(const ExploredFunction &Function, const FunctionGraph &Graph,
               uint32_t From, uint32_t Call, std::vector<uint32_t> &Seen,
               uint32_t Stamp, ConsumesInput Consumes) {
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
      if (Ends) {
        // Passing a value to a proved consumer is itself a read of ST0.
        if (!Holds && Consumes(Insn))
          return 1;
        break;
      }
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
va_t callSlot(llvm::ArrayRef<WalkOp> Ops) {
  for (const WalkOp &Call : Ops) {
    if (Call.Opcode != NdOp::INDIR_CALL || Call.NumInputs < 1)
      continue;
    if (Call.Inputs[0].isConst())
      return Call.Inputs[0].Offset;
    for (const WalkOp &Load : Ops)
      if (Load.Opcode == NdOp::LOAD && Load.Output == Call.Inputs[0] &&
          Load.NumInputs == 1 && Load.Inputs[0].isConst())
        return Load.Inputs[0].Offset;
  }
  return InvalidVA;
}

} // namespace

bool neverd::fast::bindMMXContext(const BinaryImage &Image, va_t Address,
                                  std::vector<LowOp> &Ops) {
  if (!x87ContextOwnsStack(Image.Arch, Image.abiFormat(),
                           Image.X87ContextOverride))
    return false;

  X87MMXAccess MMX;
  // The emulator addresses registers and temporaries by byte offset.
  // A pure register operation can have no temporaries of its own.
  uint64_t Next = TmpBase;
  const auto Check = [&](const NdVar &V) {
    if (V.isTemp()) {
      if (!V.Size || V.Offset > UINT64_MAX - V.Size)
        return false;
      Next = std::max(Next, V.Offset + V.Size);
    }
    // Only a whole MMX value fits an instruction-local temporary. Leave
    // partial writes and typed stack values to the existing stack walk.
    if (V.isReg() && V.Offset >= x86reg::ST0 && V.Offset < x86reg::FPU_SW)
      return V.Size == X87MMXAccess::Bytes && X87MMXAccess::slot(V).has_value();
    return true;
  };
  for (const LowOp &Op : Ops) {
    if (!Check(Op.Output))
      return false;
    for (unsigned I = 0; I < Op.NumInputs; ++I)
      if (!Check(Op.Inputs[I]))
        return false;
    MMX.observe(Op);
  }
  static_assert(X87MMXAccess::Bytes == TmpStride);
  if (MMX.empty() ||
      Next > UINT64_MAX - X87MMXAccess::Slots * TmpStride - (TmpStride - 1))
    return false;
  Next = llvm::alignTo(Next, TmpStride);

  // The context handle is the same one the lifter gives x87 instructions.
  // No physical slot escapes as a typed stack value between instructions.
  const auto Location = [&](unsigned Slot) {
    return NdVar::tmp(Next + Slot * TmpStride, X87MMXAccess::Bytes);
  };
  const auto Rewrite = [&](NdVar &V) {
    if (auto Slot = X87MMXAccess::slot(V))
      V = Location(*Slot);
  };
  for (LowOp &Op : Ops) {
    Rewrite(Op.Output);
    for (unsigned I = 0; I < Op.NumInputs; ++I)
      Rewrite(Op.Inputs[I]);
  }
  const auto Emit = [&](Intrinsic Id, va_t At) -> LowOp & {
    auto &Op = Ops.emplace_back();
    Op.Opcode = NdOp::INTRINSIC;
    Op.Addr = At;
    Op.addInput(NdVar::cst(unsigned(Id), 2));
    Op.addInput(NdVar::reg(x86reg::X87ContextHandle, 8));
    return Op;
  };
  const size_t Original = Ops.size();
  MMX.before(Address, Emit, Location);
  std::rotate(Ops.begin(), Ops.begin() + Original, Ops.end());
  MMX.after(Address, Emit, Location);
  return true;
}

/// A failure to place TOP does not erase the integer instructions around it.
/// Keep the entire affected register bank opaque. Retaining only the first
/// bad operation could make a later instruction read a stale physical slot.
bool neverd::fast::listUnplacedX87(ExploredFunction &Function,
                                   const BinaryImage &Image,
                                   const RegisterModel &Registers,
                                   const CallFacts &Facts) {
  bool HasIntegerWork = false, HasCall = false, ReadsFloating = false;
  bool HasFloatingStore = false, PushesFloating = false;
  bool ChangesStack = false, UsesPhysicalMMX = false;
  const bool Wide = Image.Arch == Arch::X64;
  for (ExploredInstruction &Insn : Function.Instructions) {
    HasCall |= Insn.Calls;
    // A conditional external arm has no argument snapshot. Other
    // transfers check the final target when taking that snapshot.
    if (Insn.Leaves == Transfer::ConditionalJump &&
        ((Insn.LeavesFunction && isAddressKey(Insn.Target) &&
          Facts.StackInputs.contains(Insn.Target)) ||
         (Insn.FallsIntoEntry && isAddressKey(Insn.Address + Insn.Size) &&
          Facts.StackInputs.contains(Insn.Address + Insn.Size))))
      Function.MissingStackInputs.insert(Insn.Address);
    if (Insn.Gap)
      continue;
    const auto Ops = Function.Ops[Insn];
    const auto NamesStack = [](const WalkOp &Op) {
      if (stackRegister(Op.Output) >= 0)
        return true;
      for (unsigned I = 0; I < Op.NumInputs; ++I)
        if (stackRegister(Op.Inputs[I]) >= 0)
          return true;
      return false;
    };
    if (Insn.StackIn == Insn.StackOut && !llvm::any_of(Ops, NamesStack) &&
        !(Insn.Intrinsic && stackUse(Function, Insn).Empties)) {
      // A bare transfer of an unplaced floating argument is not an
      // independent integer computation.
      HasIntegerWork |= !Insn.Calls && Insn.Leaves == Transfer::None &&
                        llvm::any_of(Ops, [](const WalkOp &Op) {
                          return Op.Output.isReg() || Op.Opcode == NdOp::STORE;
                        });
      continue;
    }
    if (!Insn.Size || Insn.Template || Insn.Calls ||
        Insn.Leaves != Transfer::None)
      return false;
    // The decoder supplies the extent and clobbers even when a fixup
    // or a writable mapping prevents quoting the original bytes. A
    // fallthrough into another entry still snapshots the opaque bank.
    const StackUse Use = stackUse(Function, Insn);
    // On Win64 admit only physical MMX accesses. A true x87 stack
    // imbalance still prevents establishing the result convention.
    if (Wide && !Use.Partial)
      return false;
    UsesPhysicalMMX |= Use.Partial;
    auto &Gap = Function.Gaps[Insn.Address];
    Gap.OpaqueFloating = true;
    // A memory operand can be RIP-relative on x64. Replaying the same
    // bytes elsewhere could access a different object.
    const bool MayUsePC =
        Wide && llvm::any_of(Ops, [](const WalkOp &Op) {
          return Op.Opcode == NdOp::LOAD || Op.Opcode == NdOp::STORE;
        });
    if (!MayUsePC)
      if (const auto Bytes =
              readImmutableCodeBytes(Image, Insn.Address, Insn.Size))
        Gap.Reason = x86AssemblyBytes(*Bytes);
    ReadsFloating |= Use.Deepest >= 0;
    PushesFloating |= Use.Pops < 0;
    if (!Gap.Reason.empty()) {
      // A load into the stack accesses memory even without proof that
      // the next callee consumes the value. Keep its encoding only.
      const bool PushesFromMemory =
          Use.Pops < 0 &&
          llvm::any_of(
              Ops, [](const WalkOp &Op) { return Op.Opcode == NdOp::LOAD; });
      // A pop changes the bank even without a store. So does an exchange
      // at an entry boundary, or an MMX operation that reads and writes
      // physical registers. Neither proves a depth or a calling convention.
      const bool ReadsBank = (Insn.FallsIntoEntry && Use.Deepest > 0) ||
                             (Use.Partial && Use.Deepest >= 0);
      ChangesStack |= Use.Pops > 0 || PushesFromMemory ||
                      (ReadsBank && llvm::any_of(Ops, [](const WalkOp &Op) {
                         return stackRegister(Op.Output) >= 0;
                       }));
    }
    for (const WalkOp &Op : Ops) {
      HasFloatingStore |= Op.Opcode == NdOp::STORE;
      const WalkVar &Out = Op.Output;
      if (!Out.isReg() || stackRegister(Out) >= 0)
        continue;
      // A status transfer can write part of an integer register. Lose
      // every cell it touches, including individual condition flags.
      for (unsigned I = 0; I < Out.Size; ++I) {
        uint32_t Cell;
        unsigned Within;
        if (!Registers.locate(Out.Offset + I, Cell, Within) ||
            Cell == Registers.StackPointer)
          return false;
        const auto Offset = Registers.cellOffset(Cell);
        if (!llvm::is_contained(Gap.Writes, Offset))
          Gap.Writes.push_back(Offset);
      }
    }
    Insn.Gap = true;
    Insn.Intrinsic = false;
    Insn.Count = 0;
  }
  // A store or a local computation is worth showing even without integer
  // work. Neither a lone read nor a push followed only by a transfer
  // establishes an incoming or outgoing floating argument.
  if (Wide && !UsesPhysicalMMX)
    return false;
  return HasIntegerWork || HasFloatingStore || ChangesStack ||
         ((HasCall || PushesFloating) && ReadsFloating);
}

std::string neverd::fast::x87StackName(unsigned Slot) {
  return "st" + std::to_string((EmptyTop - 1 - static_cast<int>(Slot)) &
                               (StackRegisters - 1));
}

bool neverd::fast::rebaseX87Stack(ExploredFunction &Function,
                                  const FunctionGraph &Graph,
                                  const CallFacts *Facts, bool CanTakeInput,
                                  bool Listing, bool &ReturnsOnStack,
                                  std::string &Why) {
  Function.UnprovedStackAt = InvalidVA;
  bool &TakesInput = Function.TakesStackInput;
  TakesInput = false;
  Function.MissingStackInputs.clear();
  ReturnsOnStack = false;
  const auto Consumes = [&](const ExploredInstruction &Insn) {
    if (!Facts || Facts->StackInputs.empty())
      return false;
    const bool Direct = Insn.Calls || Insn.LeavesFunction;
    if (Direct &&
        (Insn.Target == InvalidVA || !Facts->StackInputs.contains(Insn.Target)))
      return false;
    if (Insn.FallsIntoEntry &&
        !Facts->StackInputs.contains(Insn.Address + Insn.Size))
      return false;
    return Direct || Insn.FallsIntoEntry;
  };
  // Whether what the instruction calls, or jumps to as a call, returns a
  // value on the stack.
  const auto Pushes = [&](const ExploredInstruction &Insn) {
    if (!Facts)
      return false;
    if (Insn.Target != InvalidVA)
      return Facts->StackResults.count(Insn.Target) != 0;
    const va_t Slot = callSlot(Function.Ops[Insn]);
    return Slot != InvalidVA && Facts->SlotStackResults.count(Slot) != 0;
  };
  // Where no instruction names a register of the stack, only calls change
  // what it holds: nothing, where none is of a function that returns a
  // value on it.
  const bool Named = Function.UsesUnfollowed;
  if (!Named && (!Facts || (Facts->StackResults.empty() &&
                            Facts->SlotStackResults.empty() &&
                            Facts->StackInputs.empty())))
    return true;
  if (!Named && llvm::none_of(Function.Instructions,
                              [&](const ExploredInstruction &Insn) {
                                return (Insn.Calls || Insn.LeavesFunction ||
                                        Insn.FallsIntoEntry) &&
                                       (Pushes(Insn) || Consumes(Insn));
                              }))
    return true;
  // Reading ST0 before any push requires one incoming value, including
  // when the first operation duplicates it before a later pop.
  // A direct tail dispatcher may forward it when every exit consumes
  // the same input. Check the entire walk at that depth before publishing.
  if (CanTakeInput && Graph.Entry != NoBlock) {
    const Block &Entry = Graph.Blocks[Graph.Entry];
    int Local = 0;
    for (uint32_t I = Entry.First; I < Entry.First + Entry.Count; ++I) {
      const auto &Insn = Function.Instructions[I];
      if (Insn.Gap)
        break;
      if (Insn.Calls || Insn.LeavesFunction || Insn.FallsIntoEntry) {
        TakesInput = !Local && Consumes(Insn) &&
                     (Insn.Leaves != Transfer::ConditionalJump ||
                      (Insn.LeavesFunction && Insn.FallsIntoEntry));
        break;
      }
      const StackUse Use = stackUse(Function, Insn);
      if (Use.Partial || Use.Empties)
        break;
      // Local pushes cover the incoming top. The first read just
      // below them can still prove a single input. Check all paths
      // with that extra value before publishing it to callers.
      if (Use.Deepest >= Local || Use.Pops > Local) {
        TakesInput = Use.Deepest == Local;
        break;
      }
      Local -= Use.Pops;
      // Once the local stack empties, a later transfer cannot prove
      // an incoming value was forwarded across that pop.
      if ((Use.Pops > 0 && !Local) || Local >= StackRegisters)
        break;
    }
  }
  // The values the stack holds where each block starts, or -1 where no
  // path has reached it yet.
  std::vector<int8_t> Start(Graph.Blocks.size(), -1);
  // The blocks leftByCall followed, for each call it looked past.
  const bool CheckStackAfterCalls =
      Named || (Facts && !Facts->StackInputs.empty());
  std::vector<uint32_t> Seen(CheckStackAfterCalls ? Graph.Blocks.size() : 0, 0);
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
      // An unwinding entry always starts with an empty stack.
      if (Id != Graph.Entry && !B.ExceptionEntry)
        continue;
      Start[Id] = Id == Graph.Entry && TakesInput;
    }
    int Holds = Start[Id];
    for (uint32_t I = B.First; I != B.First + B.Count; ++I) {
      ExploredInstruction &Insn = Function.Instructions[I];
      const StackUse Use = stackUse(Function, Insn);
      if (Use.Partial) {
        Why = "it uses the MMX registers, which are x87's, at " +
              hex(Insn.Address);
        Function.UnprovedStackAt = Insn.Address;
        return false;
      }
      // An empty register read, or the stack popped past its bottom or
      // pushed past its eight registers, is no value the text could show.
      if (Use.Deepest >= Holds) {
        Why = "it reads the x87 register stack where it holds " +
              Holding(Holds) + ", at " + hex(Insn.Address);
        Function.UnprovedStackAt = Insn.Address;
        return false;
      }
      const int After = Use.Empties ? 0 : Holds - Use.Pops;
      if (After < 0) {
        Why = "it pops the x87 register stack where it holds " +
              Holding(Holds) + ", at " + hex(Insn.Address);
        Function.UnprovedStackAt = Insn.Address;
        return false;
      }
      if (After > StackRegisters) {
        Why = "it pushes a ninth value on the x87 register stack, at " +
              hex(Insn.Address);
        Function.UnprovedStackAt = Insn.Address;
        return false;
      }
      // The names the instruction's operations give, moved to this top,
      // where they give any, and the top they name from with them.
      if (Named)
        if (const unsigned By =
                ((EmptyTop - Holds) - Insn.StackIn) & (StackRegisters - 1)) {
          if (Insn.NamesUnfollowed)
            for (WalkOp &Op : Function.Ops.edit(Insn)) {
              shift(Op.Output, By);
              for (uint8_t Input = 0; Input < Op.NumInputs; ++Input)
                shift(Op.Inputs[Input], By);
            }
          Insn.StackIn = (Insn.StackIn + By) & (StackRegisters - 1);
          Insn.StackOut = (Insn.StackOut + By) & (StackRegisters - 1);
        }
      const bool Calls =
          Insn.Calls || Insn.LeavesFunction || Insn.FallsIntoEntry;
      const bool Input = Calls && Consumes(Insn);
      // A consumer's proof may depend only on other proved consumers.
      // In particular a recursive call cannot supply its own evidence.
      // In a listing an already consumed input cannot cross a later
      // call on an empty stack. This is never evidence for callers.
      if (TakesInput && Calls && !Input && (!Listing || Holds != 0)) {
        Why = "its x87 input crosses an unproved call at " + hex(Insn.Address);
        Function.UnprovedStackAt = Insn.Address;
        return false;
      }
      const bool Conditional = Insn.Leaves == Transfer::ConditionalJump;
      if (Listing && Input && !Holds) {
        // Keep the transfer, but never pass a stale register value.
        Function.MissingStackInputs.insert(Insn.Address);
      } else if (Calls && Holds != static_cast<int>(Input)) {
        Why = "the x87 stack holds " + values(Holds) + " at the call at " +
              hex(Insn.Address);
        Function.UnprovedStackAt = Insn.Address;
        return false;
      }
      if (Input && Conditional && Insn.LeavesFunction != Insn.FallsIntoEntry) {
        // Only the external arm consumes ST0. The local successor still
        // sees the stack as it was before the branch.
        if (!Leave(0, Insn.Address))
          return false;
        continue;
      }
      Holds = Input ? 0 : After;
      if (!Input && Calls && Pushes(Insn))
        ++Holds;
      else if (!Input && CheckStackAfterCalls && Insn.Calls &&
               !Insn.LeavesFunction)
        Holds += leftByCall(Function, Graph, Id, I, Seen, ++Stamp, Consumes);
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
      const auto &First = Function.Instructions[Graph.Blocks[Next].First];
      // A terminal diagnostic reads no register. No stack depth flows
      // beyond it, so its incoming paths need not agree on a top.
      if (Listing && First.Gap && First.Leaves == Transfer::Stop)
        return true;
      Function.UnprovedStackAt = First.Address;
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
  if (TakesInput && Leaves != 0) {
    Why = "its entry reads an x87 argument without a balanced return";
    return false;
  }
  if (Leaves > 1) {
    Why = "it leaves with the x87 stack holding " + values(Leaves);
    return false;
  }
  ReturnsOnStack = Leaves == 1;
  return true;
}
