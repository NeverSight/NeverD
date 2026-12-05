//===- RegistrationCallFault.cpp - Bound PE32 memory faults ---------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// Walk the closed integer prefix of a plain callee in its parent's actual
/// stack coordinates. A fault starts a new search at the faulting load.
//===----------------------------------------------------------------------===//

#include "RegistrationCallFault.h"

#include "RegistrationABIPrivate.h"
#include "RegistrationFrameBranch.h"
#include "RegistrationMemoryPermissions.h"
#include "RegistrationSourceCall.h"

#include "neverd/Limits.h"
#include "neverd/ir/low/CFGBuilder.h"
#include "neverd/lift/X86/X86Regs.h"
#include "neverd/loader/BinaryImage.h"

namespace neverd::registration_state {
std::optional<SEHExceptionOrigin> checkedPlainCallReadFault(
    const BinaryImage &Image, const LowFunc &Caller, const LowOp &Call,
    const FrameState &Parent, const std::set<int32_t> &Initialized,
    size_t &Work, const std::map<int32_t, FrameValue> *BorrowedWords,
    std::set<std::pair<int32_t, int32_t>> *BorrowedReads) {
  constexpr unsigned StackRegister = x86reg::RSP / x86reg::GeneralRegStride;
  const auto Entry = Parent.Registers[StackRegister];
  if (!Entry.Offset || Entry != FrameValue::frame(*Entry.Offset) ||
      *Entry.Offset < -limits::kMaxFrameSize + 4 || *Entry.Offset > -4 ||
      Parent.CallbackEntry || Image.Arch != Arch::X86 ||
      Image.Bits != Bitness::Bits32 || Image.Format != BinaryFormat::COFF ||
      Image.IsRelocatable || Image.getSegmentFor(0) ||
      !checkedRegistrationDirectCall(Image, Caller, Call, Work))
    return std::nullopt;
  const auto Target = Call.Inputs[0].Offset;
  if (!registration_abi::isPlainRegistrationCalleeEntry(Image, Target))
    return std::nullopt;
  Decoder Dec;
  if (!Dec.init(Image))
    return std::nullopt;
  auto Function = CFGBuilder().buildIntegerFrameProof(Image, Dec, Target, "");
  if (Function.ExceptionMetadata || !Function.hasCompleteLiftCoverage() ||
      !registration_abi::chargeDecodedCallee(Work, Function))
    return std::nullopt;
  std::map<va_t, const LowBlock *> Blocks;
  for (const auto &Block : Function.Blocks)
    if (!Blocks.emplace(Block.StartAddr, &Block).second)
      return std::nullopt;
  const auto IdAt = [&](va_t VA) -> std::optional<int> {
    const auto It = Blocks.find(VA);
    return It == Blocks.end() ? std::nullopt : std::optional(It->second->Id);
  };
  const int32_t CallerSP = *Entry.Offset;
  const int32_t ReturnSlot = CallerSP - 4;
  FrameState Frame = Parent;
  Frame.Registers[StackRegister] = FrameValue::frame(ReturnSlot);
  std::set<int32_t> LocalBytes;
  std::set<std::pair<int32_t, int32_t>> Reads;
  std::set<va_t> Visited;
  va_t PC = Target;
  while (Blocks.contains(PC) && Visited.insert(PC).second) {
    const auto &Block = *Blocks.at(PC);
    FrameTransfer Transfer(Frame, 0);
    for (const auto &Insn : Block.InstructionBoundaries) {
      if (Insn.Address != PC || !Insn.Size || !Insn.OpCount ||
          Insn.FirstOp > Block.Ops.size() ||
          Insn.OpCount > Block.Ops.size() - Insn.FirstOp ||
          !registration_abi::chargeCalleeWork(Work, Insn.Size + 1) ||
          !registration_abi::hasImmutableCalleeInstruction(Image, Insn, Dec))
        return std::nullopt;
      PC += Insn.Size;
      Transfer.beginInstruction(Insn.Address);
      for (const auto &Op :
           llvm::ArrayRef(Block.Ops).slice(Insn.FirstOp, Insn.OpCount)) {
        if (!registration_abi::chargeCalleeWork(Work, Frame.cellCount() + 1) ||
            Op.MemoryAddressSpace != NdMemoryAddressSpace::Default ||
            Op.MemoryOrdering != NdMemoryOrdering::None)
          return std::nullopt;
        auto Value = Transfer.evaluate(Op, false);
        if (Op.Opcode == NdOp::LOAD || Op.Opcode == NdOp::STORE) {
          const auto M = lowMemoryOperands(Op);
          if (!M.Complete || !M.Address || !M.AccessSize || M.AccessSize > 4)
            return std::nullopt;
          const auto Address = Transfer.read(*M.Address);
          if (Op.Opcode == NdOp::LOAD && Address == FrameValue::constant(0)) {
            // The null page of a Windows user process raises
            // STATUS_ACCESS_VIOLATION.
            constexpr uint32_t AccessViolation = 0xc0000005;
            if (BorrowedReads)
              BorrowedReads->insert(Reads.begin(), Reads.end());
            return SEHExceptionOrigin{Op.Addr, Op.Seq, AccessViolation};
          }
          const auto SP = Frame.Registers[StackRegister].Offset;
          if (!Address.Offset ||
              Address != FrameValue::frame(*Address.Offset) || !SP)
            return std::nullopt;
          const int32_t At = *Address.Offset;
          const int64_t End = int64_t(At) + M.AccessSize;
          const bool Local = At >= *SP && End <= ReturnSlot;
          const bool Borrowed = At >= CallerSP && End <= 0;
          if (M.StoredValue) {
            if (!Local)
              return std::nullopt;
            Frame.store(At, M.AccessSize, Transfer.read(*M.StoredValue));
            for (int32_t I = At; I < End; ++I)
              LocalBytes.insert(I);
          } else if (At > 0 && End <= INT32_MAX && BorrowedWords &&
                     BorrowedReads) {
            // Positive coordinates can refer to a borrow in the enclosing
            // frame. Only the caller-authenticated word supplies storage.
            if (!registration_abi::chargeCalleeWork(Work,
                                                    1 + BorrowedWords->size()))
              return std::nullopt;
            auto It = BorrowedWords->upper_bound(At);
            if (It == BorrowedWords->begin() ||
                End > int64_t(std::prev(It)->first) + 4)
              return std::nullopt;
            Reads.emplace(At, int32_t(End));
            Value = Frame.load(At, M.AccessSize);
          } else {
            if (!Local && !Borrowed)
              return std::nullopt;
            const auto &Bytes = Local ? LocalBytes : Initialized;
            for (int32_t I = At; I < End; ++I)
              if (!Bytes.contains(I))
                return std::nullopt;
            Value = Frame.load(At, M.AccessSize);
          }
        } else if (Op.Opcode == NdOp::RETURN ||
                   !registration_abi::hasClosedRegistrationIntegerEffect(Op))
          return std::nullopt;
        Transfer.write(Op, Value);
        const auto CurrentSP = Frame.Registers[StackRegister].Offset;
        if (!CurrentSP || *CurrentSP < -limits::kMaxFrameSize ||
            *CurrentSP > ReturnSlot)
          return std::nullopt;
        LocalBytes.erase(LocalBytes.begin(),
                         LocalBytes.lower_bound(*CurrentSP));
      }
    }
    if (auto Next = knownFrameBranchTarget(Block, Transfer, IdAt))
      PC = *Next;
    else if (Block.Succs.size() != 1 || IdAt(PC) != Block.Succs.front())
      return std::nullopt;
  }
  return std::nullopt;
}
} // namespace neverd::registration_state
