//===- FastExplore.cpp - Function exploration for the fast route ----------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// The fast route's walk over one function's instructions.
///
//===----------------------------------------------------------------------===//

#include "FastExplore.h"

#include "neverd/decode/InstructionRelocations.h"
#include "neverd/fast/Limits.h"
#include "neverd/ir/NdOps.h"
#include "neverd/libc/LibCNames.h"
#include "neverd/libc/NoReturnLoadedTarget.h"
#include "neverd/loader/BinaryImage.h"
#include "neverd/loader/ExceptionEntryPoints.h"
#include "neverd/loader/ExecutableCodeOwnerIndex.h"

#include "llvm/ADT/STLExtras.h"
#include "llvm/ADT/StringExtras.h"

#include <algorithm>

using namespace neverd;
using namespace neverd::fast;

namespace {

std::string hex(va_t Address) { return "0x" + llvm::utohexstr(Address); }

} // namespace

FunctionExplorer::FunctionExplorer(const BinaryImage &Image,
                                   llvm::ArrayRef<va_t> SortedEntries,
                                   const ExecutableCodeOwnerIndex &Owners,
                                   const libc::NoReturnTargetIndex &NoReturn)
    : Image(Image), Entries(SortedEntries), Owners(Owners), NoReturn(NoReturn),
      Ready(Dec.init(Image)) {}

bool FunctionExplorer::startsAnotherFunction(va_t Address) {
  if (Address == Current)
    return false;
  if (!std::binary_search(Entries.begin(), Entries.end(), Address))
    return !ImportStubs.empty() && Address >= ImportStubs.front() &&
           Address <= ImportStubs.back() &&
           std::binary_search(ImportStubs.begin(), ImportStubs.end(), Address);
  if (std::binary_search(CurrentExceptionEntries->begin(),
                         CurrentExceptionEntries->end(), Address))
    return false;
  const auto [Owned, New] = OwnedParts.try_emplace(Address, false);
  if (New)
    Owned->second =
        isExplicitlyOwnedFunctionFragment(Image, Current, Address, &Owners);
  return !Owned->second;
}

va_t FunctionExplorer::boundaryAfter(va_t Address) {
  for (const auto *Next =
           std::upper_bound(Entries.begin(), Entries.end(), Address);
       Next != Entries.end(); ++Next)
    if (startsAnotherFunction(*Next))
      return *Next;
  return InvalidVA;
}

bool FunctionExplorer::enterCode(va_t Address) {
  if (Address >= CodeBegin && Address < CodeEnd)
    return true;
  CodeBegin = CodeEnd = 0;
  if (!Image.hasExecutableCodeOwnerAt(Address, &Owners))
    return false;
  const Segment *Seg = Image.getSegmentFor(Address);
  if (!Seg || Address - Seg->VA >= Seg->Data.size())
    return false;
  CodeBytes = Seg->Data.data();
  CodeBase = Seg->VA;
  CodeLimit = Seg->VA + Seg->Data.size();
  CodeBegin = Address;
  CodeEnd = Address + 1;
  // The section or section-less segment that holds a code address is code
  // throughout, but for the data islands a Mach-O image declares inside it;
  // an address that is code for another reason speaks only for itself.
  if (Image.MachODataInCode.empty() && Image.isCodeAddress(Address))
    if (const std::optional<va_t> End = Image.mappedObjectOwnerEnd(Address);
        End && *End > Address)
      CodeEnd = *End;
  return true;
}

bool FunctionExplorer::neverReturnsFrom(va_t Target) {
  const auto [Answer, New] = NoReturnTargets.try_emplace(Target, false);
  if (New)
    Answer->second = NoReturn.contains(Image, Target) ||
                     (AlsoNeverReturn && AlsoNeverReturn->count(Target));
  return Answer->second;
}

bool FunctionExplorer::neverReturnsThrough(va_t Slot) {
  const auto [Answer, New] = NoReturnSlots.try_emplace(Slot, false);
  if (New)
    Answer->second = libc::isNoReturnLoadedTarget(Image, Slot, &NoReturn);
  return Answer->second;
}

void FunctionExplorer::explore(va_t Entry, ExploredFunction &Function) {
  Function.clear();
  Function.Entry = Entry;
  if (!Ready) {
    Function.Refusal = "no decoder for the image";
    return;
  }
  Seen.clear();
  Pending.clear();
  OwnedParts.clear();
  Current = Entry;
  CurrentExceptionEntries = &Function.ExceptionEntries;
  // The decoder's state that runs from one instruction to the next starts
  // over with each function, so a function lifts the same whichever was
  // read before it. Named for its first user; it does nothing for other
  // targets.
  Dec.resetX86FpuState();

  // The tables' handlers are reached by unwinding, which no instruction of
  // the function names.
  const ExceptionFunction *Unwind =
      Image.ExceptionMetadata.findFunctionEntry(Entry);
  if (!Unwind || Unwind->Kind != RuntimeFunctionKind::Primary)
    Unwind = Image.ExceptionMetadata.findFunction(Entry);
  if (Unwind) {
    visitExceptionEntryPoints(*Unwind, [&](va_t Address, ExceptionEntryKind) {
      Function.ExceptionEntries.push_back(Address);
    });
    llvm::sort(Function.ExceptionEntries);
    Function.ExceptionEntries.erase(
        std::unique(Function.ExceptionEntries.begin(),
                    Function.ExceptionEntries.end()),
        Function.ExceptionEntries.end());
    for (va_t Address : llvm::reverse(Function.ExceptionEntries))
      Pending.push_back(Address);
  }
  Pending.push_back(Entry);
  walk(Function);
}

void FunctionExplorer::extend(ExploredFunction &Function,
                              llvm::ArrayRef<va_t> Targets) {
  if (!Function.Refusal.empty())
    return;
  for (va_t Target : Targets) {
    if (startsAnotherFunction(Target)) {
      Function.Instructions.clear();
      Function.Ops.clear();
      Pending.clear();
      Function.Refusal = "a jump table names " + hex(Target) +
                         ", where another function starts";
      return;
    }
    if (!Seen.count(Target))
      Pending.push_back(Target);
  }
  if (!Pending.empty())
    walk(Function);
}

void FunctionExplorer::walk(ExploredFunction &Function) {
  const va_t Entry = Function.Entry;
  std::vector<ExploredInstruction> &Instructions = Function.Instructions;
  std::vector<LowOp> &Ops = Function.Ops;
  auto Refuse = [&](std::string Why) {
    Instructions.clear();
    Ops.clear();
    Pending.clear();
    Function.Refusal = std::move(Why);
  };

  while (!Pending.empty()) {
    va_t Cur = Pending.pop_back_val();
    // The first start of another function above this path's start: reaching
    // it by falling through leaves the function.
    const va_t Boundary = boundaryAfter(Cur);
    while (true) {
      if (Cur == Boundary) {
        // The path fell into the next function, which is a tail call the
        // last instruction's record keeps.
        if (!Instructions.empty() &&
            Instructions.back().Address + Instructions.back().Size == Cur)
          Instructions.back().FallsIntoEntry = true;
        break;
      }
      if (!Seen.insert(Cur).second)
        break;
      if (Instructions.size() >= limits::kMaxFunctionInstructions)
        return Refuse("more than " +
                      std::to_string(limits::kMaxFunctionInstructions) +
                      " instructions");
      if (!enterCode(Cur))
        return Refuse("the path reaches " + hex(Cur) + ", which is not code");
      DecodedExecutionUnit Unit;
      const int Size = Dec.decodeUnitForLift(
          CodeBytes + (Cur - CodeBase), static_cast<size_t>(CodeLimit - Cur),
          Cur, Unit);
      const DecodedInsn &DI = Unit.Head;
      if (Size <= 0)
        return Refuse("no instruction decodes at " + hex(Cur));
      const va_t Next = Cur + static_cast<va_t>(Size);
      if (Next < Cur)
        return Refuse("the instruction at " + hex(Cur) +
                      " runs past the address space");
      if (Next > CodeEnd &&
          !Image.hasExecutableCodeOwnerRange(Cur, static_cast<uint64_t>(Size)))
        return Refuse("the instruction at " + hex(Cur) +
                      " runs past the end of its code");
      if (Boundary != InvalidVA && Cur < Boundary && Next > Boundary)
        return Refuse("the instruction at " + hex(Cur) +
                      " runs into the function at " + hex(Boundary));
      // A relocation the loader left unapplied was to fill a field of this
      // instruction: its bytes are still the assembler's placeholder.
      if (DI.UD0Tail.Size || Image.hasUnappliedCodeRelocation(Cur, Size))
        return Refuse("the instruction at " + hex(Cur) +
                      " has bytes this route does not read");

      ExploredInstruction Insn;
      Insn.Address = Cur;
      Insn.Size = static_cast<uint16_t>(Size);
      Insn.First = static_cast<uint32_t>(Ops.size());
      const InstructionRelocations Relocations =
          instructionRelocations(Image, DI);
      try {
        Dec.liftUnitToLow(Unit, Ops, Relocations.Addresses,
                          Relocations.Scalars);
      } catch (const UnliftedInstruction &Failure) {
        return Refuse(Failure.what());
      }
      // A call or a jump through a slot that always holds one of the
      // image's own functions goes to that function.
      if (!Image.ConstantCodeSlots.empty())
        for (uint32_t I = Insn.First; I != Ops.size(); ++I) {
          LowOp &Op = Ops[I];
          if ((Op.Opcode != NdOp::INDIR_CALL && Op.Opcode != NdOp::INDIR_BR) ||
              Op.NumInputs < 1 || !Op.Inputs[0].isConst())
            continue;
          const auto Slot = Image.ConstantCodeSlots.find(Op.Inputs[0].Offset);
          if (Slot == Image.ConstantCodeSlots.end())
            continue;
          Op.Opcode = Op.Opcode == NdOp::INDIR_CALL ? NdOp::CALL : NdOp::BRANCH;
          Op.Inputs[0] = NdVar::cst(Slot->second, Op.Inputs[0].Size);
        }
      Insn.Count = static_cast<uint32_t>(Ops.size()) - Insn.First;

      bool Continues = true;
      for (uint32_t I = Insn.First, E = Insn.First + Insn.Count; I != E; ++I) {
        const LowOp &Op = Ops[I];
        const bool Direct = Op.NumInputs >= 1 && Op.Inputs[0].isConst();
        if (!Function.UsesUnfollowed && UnfollowedBegin != UnfollowedEnd) {
          const auto Unfollowed = [&](const NdVar &Var) {
            return Var.isReg() && Var.Offset >= UnfollowedBegin &&
                   Var.Offset < UnfollowedEnd;
          };
          Function.UsesUnfollowed = Unfollowed(Op.Output);
          for (uint8_t Input = 0; Input < Op.NumInputs; ++Input)
            Function.UsesUnfollowed |= Unfollowed(Op.Inputs[Input]);
        }
        switch (Op.Opcode) {
        case NdOp::BRANCH:
          Insn.Leaves = Transfer::Jump;
          if (Direct)
            Insn.Target = Op.Inputs[0].Offset;
          else
            Insn.Leaves = Transfer::IndirectJump;
          break;
        case NdOp::COND_BR:
          Insn.Leaves = Transfer::ConditionalJump;
          if (Direct)
            Insn.Target = Op.Inputs[0].Offset;
          else
            return Refuse("the conditional jump at " + hex(Cur) +
                          " has a computed target");
          break;
        case NdOp::INDIR_BR:
          Insn.Leaves = Transfer::IndirectJump;
          break;
        case NdOp::CALL:
          Insn.Calls = true;
          if (Direct) {
            Insn.Target = Op.Inputs[0].Offset;
            Insn.CallNeverReturns = neverReturnsFrom(Insn.Target);
          }
          break;
        case NdOp::INDIR_CALL:
          Insn.Calls = true;
          // A call through a constant slot names the slot, not the callee.
          // One through a register the walk cannot follow; whoever reads
          // the function's values says where it does not come back.
          if (Direct)
            Insn.CallNeverReturns = neverReturnsThrough(Op.Inputs[0].Offset);
          else
            Insn.CallNeverReturns =
                std::binary_search(EndingCalls.begin(), EndingCalls.end(), Cur);
          break;
        case NdOp::RETURN:
          Insn.Leaves = Transfer::Return;
          break;
        default:
          break;
        }
      }
      if (Insn.Leaves == Transfer::None && !Insn.Calls &&
          Dec.isFunctionTerminator(DI))
        Insn.Leaves = Transfer::Stop;

      switch (Insn.Leaves) {
      case Transfer::None:
        Continues = !Insn.CallNeverReturns;
        break;
      case Transfer::ConditionalJump:
        // Another function's entry is a tail call: nothing to walk there.
        if (startsAnotherFunction(Insn.Target))
          Insn.LeavesFunction = true;
        else
          Pending.push_back(Insn.Target);
        break;
      case Transfer::Jump:
        if (startsAnotherFunction(Insn.Target))
          Insn.LeavesFunction = true;
        else
          Pending.push_back(Insn.Target);
        Continues = false;
        break;
      case Transfer::IndirectJump:
      case Transfer::Return:
      case Transfer::Stop:
        Continues = false;
        break;
      }
      Instructions.push_back(Insn);
      if (!Continues)
        break;
      Cur = Next;
    }
  }
  std::sort(Instructions.begin(), Instructions.end(),
            [](const ExploredInstruction &A, const ExploredInstruction &B) {
              return A.Address < B.Address;
            });
  // Two paths that read the same bytes as different instructions have no
  // single listing.
  for (size_t I = 1; I < Instructions.size(); ++I)
    if (Instructions[I - 1].Address + Instructions[I - 1].Size >
        Instructions[I].Address)
      return Refuse("the instructions at " + hex(Instructions[I - 1].Address) +
                    " and " + hex(Instructions[I].Address) + " overlap");
}
