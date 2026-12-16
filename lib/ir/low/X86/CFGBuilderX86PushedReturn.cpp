//===- CFGBuilderX86PushedReturn.cpp - A RET that pops a pushed label
//------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// x86 lifts a near RET as a return.  Where the slot it pops holds a code
/// address that its own block stored there, as `push label; ret` and
/// `mov [esp], label; ret` leave, the RET goes to that address instead: a
/// branch, whose code the CFG then decodes with the function's, or the tail
/// call of another function where the RET leaves the stack pointer on the
/// caller's return address.  A RET that pops its own address, as
/// `call next; ret` leaves, runs again as itself: the release of its slot,
/// then the RET.  Any other RET stays a return, for MedIR to prove what it
/// pops (lowerX86ReturnTransfers).
///
//===----------------------------------------------------------------------===//

#include "../LowStackOffsets.h"

#include "neverd/ir/TargetRegInfo.h"
#include "neverd/ir/low/CFGBuilder.h"
#include "neverd/ir/low/DirectTailCall.h"
#include "neverd/loader/BinaryImage.h"

#include "llvm/ADT/ArrayRef.h"
#include "llvm/ADT/STLExtras.h"

#include <cstdint>
#include <map>
#include <optional>
#include <vector>

namespace neverd {

namespace {

/// The bytes the near RET at \p Address releases, its slot of \p Width bytes
/// and its immediate, or none where \p Size bytes there are no near RET.
std::optional<uint16_t> nearReturnRelease(const BinaryImage &Img, va_t Address,
                                          uint32_t Size, uint16_t Width) {
  const uint8_t *Code = Img.readVA(Address, Size);
  if (!Code)
    return std::nullopt;
  if (Size == 1 && Code[0] == 0xc3)
    return Width;
  if (Size != 3 || Code[0] != 0xc2)
    return std::nullopt;
  const uint32_t Released = Width + (Code[1] | uint32_t(Code[2]) << 8);
  if (Released > UINT16_MAX)
    return std::nullopt;
  return static_cast<uint16_t>(Released);
}

/// The constant the STORE at \p Ops[\p At] writes to the whole slot \p Slot
/// bytes from the stack pointer its block starts with: an immediate, or a
/// register or temporary the block copied one into with nothing between.
std::optional<uint64_t> storedSlotConstant(const StackFrameModel &M,
                                           llvm::ArrayRef<LowOp> Ops, size_t At,
                                           const StackOffsetState &Before,
                                           int64_t Slot) {
  const LowOp &Store = Ops[At];
  if (Store.Opcode != NdOp::STORE || Store.NumInputs != 2 ||
      Store.MemoryAddressSpace != NdMemoryAddressSpace::Default)
    return std::nullopt;
  const NdVar &Address = Store.Inputs[0];
  const NdVar &Value = Store.Inputs[1];
  if (Value.Size != M.Width)
    return std::nullopt;
  const auto Where = Before.find({Address.Space, Address.Offset, Address.Size});
  if (Where == Before.end() || Where->second != StackOffsetRange{0, Slot, Slot})
    return std::nullopt;
  if (Value.isConst())
    return Value.Offset;
  for (size_t I = At; I-- > 0;) {
    const LowOp &Def = Ops[I];
    if (Def.Opcode == NdOp::CALL || Def.Opcode == NdOp::INDIR_CALL ||
        Def.Opcode == NdOp::INTRINSIC)
      return std::nullopt;
    const NdVar &Out = Def.Output;
    if (!Out.Size || Out.Space != Value.Space ||
        Out.Offset >= Value.Offset + Value.Size ||
        Value.Offset >= Out.Offset + Out.Size)
      continue;
    if (Def.Opcode == NdOp::COPY && Def.NumInputs == 1 &&
        Out.Offset == Value.Offset && Out.Size == Value.Size &&
        Def.Inputs[0].isConst() && Def.Inputs[0].Size == Value.Size)
      return Def.Inputs[0].Offset;
    return std::nullopt;
  }
  return std::nullopt;
}

} // namespace

std::map<va_t, CFGBuilder::X86PushedReturn>
CFGBuilder::classifyX86PushedReturns(const BinaryImage &Img,
                                     const LowFunc &Func) const {
  std::map<va_t, X86PushedReturn> Found;
  if ((Img.Arch != Arch::X86 && Img.Arch != Arch::X64) || Func.Blocks.empty())
    return Found;
  StackFrameModel M(Img, Func.Entry);
  M.CallsKeepStackPointer = Img.Arch == Arch::X64;
  // Offsets from the entry stack pointer, which only a tail call needs.
  std::optional<std::vector<std::optional<StackOffsetState>>> FromEntry;
  const auto EntryOffset = [&](size_t Block) -> std::optional<int64_t> {
    if (!FromEntry) {
      const size_t N = Func.Blocks.size();
      FromEntry.emplace(N);
      (*FromEntry)[0] = StackOffsetState{{M.StackPointer, {0, 0, 0}}};
      for (size_t B = 1; B < N; ++B)
        if (Func.Blocks[B].Preds.empty() ||
            !Func.Blocks[B].ExceptionalPreds.empty())
          (*FromEntry)[B] = StackOffsetState{};
      solveStackOffsets(M, Func, *FromEntry);
    }
    const auto &In = (*FromEntry)[Block];
    if (!In)
      return std::nullopt;
    const auto SP = In->find(M.StackPointer);
    if (SP == In->end() || SP->second.Base != 0 ||
        SP->second.Lo != SP->second.Hi)
      return std::nullopt;
    return SP->second.Lo;
  };
  for (size_t B = 0; B < Func.Blocks.size(); ++B) {
    const LowBlock &Block = Func.Blocks[B];
    if (Block.Ops.empty())
      continue;
    const va_t Address = Block.Ops.back().Addr;
    // A RET lifted as its jump in an earlier round ends its block with the
    // operations of that jump. It is proved again on this round's graph:
    // the target its jump added, or any entry found since, may have split
    // the block between the STORE and the RET.
    const bool Rewritten = X86PushedReturns.count(Address);
    size_t Return = Block.Ops.size() - 1;
    if (Rewritten) {
      while (Return && Block.Ops[Return - 1].Addr == Address)
        --Return;
    } else if (Block.Ops[Return].Opcode != NdOp::RETURN ||
               (Return && Block.Ops[Return - 1].Addr == Address)) {
      continue;
    }
    const auto Insn = Insns.find(Address);
    if (Insn == Insns.end() ||
        (!Rewritten &&
         (!Insn->second.IsRet || Insn->second.IsCall || Insn->second.IsCond)))
      continue;
    const std::optional<uint16_t> Released =
        nearReturnRelease(Img, Address, Insn->second.Size, M.Width);
    if (!Released ||
        llvm::none_of(llvm::ArrayRef(Block.Ops).take_front(Return),
                      [](const LowOp &Op) { return Op.Opcode == NdOp::STORE; }))
      continue;
    // Offsets from the stack pointer the block starts with.
    std::vector<StackOffsetState> Before(Return);
    StackOffsetState Local{{M.StackPointer, {0, 0, 0}}};
    for (size_t I = 0; I < Return; ++I) {
      Before[I] = Local;
      transferStackOffsets(M, Block.Ops[I], Local);
    }
    const auto SP = Local.find(M.StackPointer);
    if (SP == Local.end() || SP->second.Base != 0 ||
        SP->second.Lo != SP->second.Hi)
      continue;
    const int64_t Slot = SP->second.Lo;
    // The last operation that may write the slot the RET pops.
    std::optional<uint64_t> Value;
    for (size_t I = Return; I-- > 0;) {
      if (!mayWriteOwnReturnSlot(M, Block.Ops[I], Before[I], Slot))
        continue;
      Value = storedSlotConstant(M, Block.Ops, I, Before[I], Slot);
      break;
    }
    if (!Value)
      continue;
    const va_t Target = M.Width == 4 ? (*Value & 0xffffffffu) : *Value;
    if (!Img.hasExecutableCodeOwnerAt(Target, ExecutableCodeOwners))
      continue;
    // `call next; ret` leaves the RET's own address in its slot: the RET
    // jumps to itself and then runs again on the slot above. It is lifted as
    // the release of its slot followed by the RET, which adds no branch.
    if (Target == Address || !isTailCallTarget(Target)) {
      Found[Address] = {Target, *Released, false};
      continue;
    }
    // Another function's entry: the jump calls it where the RET leaves the
    // caller's return address on top of the stack.
    if (const auto Entry = EntryOffset(B);
        Entry && *Entry + Slot + int64_t(*Released) == 0)
      Found[Address] = {Target, *Released, true};
  }
  return Found;
}

void CFGBuilder::rewriteX86PushedReturn(const BinaryImage &Img,
                                        InsnRecord &Rec) {
  const auto It = X86PushedReturns.find(Rec.Addr);
  if (It == X86PushedReturns.end() ||
      (Img.Arch != Arch::X86 && Img.Arch != Arch::X64) || !Rec.IsRet ||
      Rec.IsCall || Rec.IsCond || Rec.Ops.size() != 1 ||
      Rec.Ops.front().Opcode != NdOp::RETURN)
    return;
  const auto &TRI = getTargetRegInfo(Img.Arch);
  const uint16_t Width = static_cast<uint16_t>(TRI.PointerSize);
  if (nearReturnRelease(Img, Rec.Addr, Rec.Size, Width) != It->second.Released)
    return;
  const va_t Target = It->second.Target;
  const NdVar SP = NdVar::reg(TRI.StackPointer, TRI.PointerSize);
  LowOp Pop;
  Pop.Opcode = NdOp::INT_ADD;
  Pop.Output = SP;
  Pop.addInput(SP);
  Pop.addInput(NdVar::scalar(It->second.Released, TRI.PointerSize));
  std::vector<LowOp> Ops{Pop};
  if (Target == Rec.Addr) {
    // The RET pops its own address, so it runs a second time, as itself.
    Ops.push_back(Rec.Ops.front());
    for (size_t I = 0; I < Ops.size(); ++I) {
      Ops[I].Addr = Rec.Addr;
      Ops[I].Seq = static_cast<int>(I);
    }
    Rec.Ops = std::move(Ops);
    return;
  }
  if (It->second.TailCall) {
    for (LowOp &Op : directTailCallOperations(Img.Arch, Rec.Addr, Target))
      Ops.push_back(std::move(Op));
  } else {
    LowOp Jump;
    Jump.Opcode = NdOp::BRANCH;
    Jump.addInput(NdVar::cst(Target, TRI.PointerSize));
    Ops.push_back(Jump);
  }
  for (size_t I = 0; I < Ops.size(); ++I) {
    Ops[I].Addr = Rec.Addr;
    Ops[I].Seq = static_cast<int>(I);
  }
  Rec.Ops = std::move(Ops);
  Rec.IsCond = Rec.IsIndirect = false;
  Rec.Immediate = Target;
  if (It->second.TailCall) {
    Rec.IsBranch = false;
    Rec.IsCall = Rec.IsRet = true;
    Rec.BranchTarget = InvalidVA;
    CallTargets.insert(Target);
    return;
  }
  Rec.IsRet = false;
  Rec.IsBranch = true;
  Rec.BranchTarget = Target;
}

} // namespace neverd
