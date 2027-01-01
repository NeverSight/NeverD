//===- CallArgCollectionX86.cpp - x86 / x86-64 call-argument ABI ----------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// x86 and x86-64 stack-argument recovery.  Both use the shared spilled-store
/// scan (slot width is TRI.PointerSize).  i386 cdecl/stdcall additionally
/// pushes each argument, so every STORE looks like slot 0: place each store
/// by its offset from the stack pointer the call is made with, or else walk
/// the pushes backward (last push is arg0).
///
//===----------------------------------------------------------------------===//

#include "../CallArgCollectionDetail.h"

#include "neverd/ir/TargetRegInfo.h"
#include "neverd/ir/med/MedABIPass.h"
#include "neverd/loader/BinaryImage.h"
#include "neverd/loader/ReadOnlyBytes.h"

#include "llvm/ADT/STLExtras.h"

#include <algorithm>

namespace neverd {
namespace call_args_detail {
namespace {

/// The piece of \p Value, \p Width bytes stored across several stack slots,
/// that the slot at byte \p Offset of it holds.  The slot a ten-byte x87
/// long double ends in holds its last two bytes, and padding read as zero.
ExprPtr slotPiece(ExprPtr Value, int64_t Width, int64_t Offset,
                  int64_t SlotBytes) {
  const int64_t Bytes = std::min(SlotBytes, Width - Offset);
  if (Width % SlotBytes != 0 &&
      (!Value->Type || Value->Type->Kind != NdTypeKind::Int))
    Value = HighExpr::makeBitCast(
        std::move(Value), NdType::makeInt(static_cast<uint16_t>(Width), false));
  ExprPtr Piece = HighExpr::makeBinop(
      NdOp::SUBBYTES, std::move(Value),
      HighExpr::makeConst(static_cast<uint64_t>(Offset), 4));
  Piece->Type = NdType::makeInt(static_cast<uint16_t>(Bytes), false);
  if (Bytes == SlotBytes)
    return Piece;
  ExprPtr Slot = HighExpr::makeUnary(NdOp::INT_ZEXT, std::move(Piece));
  Slot->Type = NdType::makeInt(static_cast<uint16_t>(SlotBytes), false);
  return Slot;
}

/// A frame reset makes the preceding ADD ESP dead. MSVC can still leave
/// that adjustment in the image. Require the call to read its target from
/// the first local just above the pushes, with the adjustment taking ESP
/// back to that slot. A gap may instead hold padding for a callee-pop call.
bool cleansToFrameSlot(const CallArgScan &Scan, int64_t Bytes) {
  if (!Scan.CallIdx || !Scan.CallStackEntryOffset || !Scan.EntryOffsetOf ||
      Bytes > INT8_MAX)
    return false;
  const auto &Load = (*Scan.Ops)[Scan.CallIdx - 1];
  const auto &Call = (*Scan.Ops)[Scan.CallIdx];
  if (Load.Dead || Load.Opcode != NdOp::LOAD || Load.NumInputs != 1 ||
      Load.MemoryAddressSpace != NdMemoryAddressSpace::Default ||
      Load.Addr != Call.Addr || Load.Output != Call.Inputs[0] ||
      Load.Output.Size != Scan.TRI->PointerSize)
    return false;
  const auto Slot = Scan.EntryOffsetOf(Load.Inputs[0]);
  if (!Slot || *Slot >= -int64_t(Scan.TRI->PointerSize) ||
      *Slot < INT8_MIN - int64_t(Scan.TRI->PointerSize) ||
      *Scan.CallStackEntryOffset != *Slot - Bytes)
    return false;
  // call [ebp+disp8]; add esp, imm8; mov esp, ebp. EBP addresses
  // the saved frame pointer one word below the entry stack.
  const auto Code = readImmutablePE32CodeBytes(*Scan.Image, Call.Addr, 8, {});
  return Code && (*Code)[0] == 0xff && (*Code)[1] == 0x55 &&
         (*Code)[2] == uint8_t(*Slot + Scan.TRI->PointerSize) &&
         (*Code)[3] == 0x83 && (*Code)[4] == 0xc4 && (*Code)[5] == Bytes &&
         (*Code)[6] == 0x8b && (*Code)[7] == 0xe5;
}

} // namespace

bool callerCleansI386Pushes(const CallArgScan &Scan, const MedCallInfo &Info,
                            llvm::ArrayRef<std::optional<MedVar>> Registers) {
  if (!Scan.Image || Scan.Image->abiFormat() != BinaryFormat::COFF ||
      !Scan.Indirect || Scan.TailJump || Scan.CalleeRegisterArgs >= 0 ||
      !Info.IsIndirect || Info.TargetAddr || Info.SourceCallHint ||
      Info.SourceCalleeType || Info.ArgumentsInCalleeRegisterOrder ||
      Info.VarArgFixedCount >= 0 || Info.IntegerRegisterArgCount != 0 ||
      Info.FloatingRegisterArgCount != 0 || Info.Args.empty() ||
      Info.StackArgumentOffsets.size() != Info.Args.size())
    return false;
  const int64_t Word = Scan.TRI->PointerSize;
  const int64_t Bytes = static_cast<int64_t>(Info.Args.size()) * Word;
  if (Info.StackArgumentSlotBytes != Word)
    return false;
  const auto &Ops = *Scan.Ops;
  const auto IsSP = [&](const MedVar &V) {
    return V.Kind == MedVar::Reg && V.RegOff == Scan.SpRegOff && V.Size == Word;
  };
  if (Scan.CallIdx + 1 >= Ops.size() ||
      Ops[Scan.CallIdx].Opcode != NdOp::INDIR_CALL ||
      Ops[Scan.CallIdx].NumInputs != 1)
    return false;
  // A caller can undo padding while a fastcall callee pops its own
  // arguments. Require the pushes to reach a known boundary and the
  // caller to undo them all, with no room for an implicit pop.
  std::optional<MedVar> SP;
  if (Scan.CallStackEntryOffset == -Bytes) {
    const auto &Restore = Ops[Scan.CallIdx + 1];
    if (Restore.Dead || Restore.Opcode != NdOp::INT_ADD ||
        Restore.NumInputs != 2 || !IsSP(Restore.Output) ||
        !IsSP(Restore.Inputs[0]) || !Restore.Inputs[1].isConst() ||
        Restore.Inputs[1].ConstVal != static_cast<uint64_t>(Bytes))
      return false;
    SP = Restore.Inputs[0];
  } else {
    // Resetting ESP from EBP also discards dead locals. An independent
    // register value may still be a receiver. Only disregard scratch
    // registers whose reaching values are themselves among the pushes.
    for (const auto &Value : Registers)
      if (Value && !llvm::is_contained(Info.Args, *Value))
        return false;
    if (!cleansToFrameSlot(Scan, Bytes))
      return false;
  }
  // A local at the call stack pointer does not establish an argument.
  // Match each recorded word to its own PUSH in reverse instruction order.
  size_t I = Scan.CallIdx;
  for (size_t K = 0; K < Info.Args.size(); ++K) {
    while (I && Ops[I - 1].Opcode != NdOp::STORE) {
      const MedOp &Op = Ops[--I];
      if (endsCallSetup(Op) || IsSP(Op.Output))
        return false;
    }
    if (I < 2 || Info.StackArgumentOffsets[K] != int64_t(K) * Word)
      return false;
    const auto &Store = Ops[--I];
    const auto &Push = Ops[--I];
    if (Store.Dead || Store.Addr == InvalidVA || Store.NumInputs != 2 ||
        Store.MemoryAddressSpace != NdMemoryAddressSpace::Default ||
        !IsSP(Store.Inputs[0]) ||
        (SP ? Store.Inputs[0] != *SP
            : Scan.EntryOffsetOf(Store.Inputs[0]) !=
                  Scan.CallStackEntryOffset) ||
        Store.Inputs[1].Size != Word || Info.Args[K].Size != Word ||
        Store.Inputs[1] != Info.Args[K] || Push.Dead ||
        Push.Addr != Store.Addr || Push.Opcode != NdOp::INT_SUB ||
        Push.NumInputs != 2 || Push.Output != Store.Inputs[0] ||
        !IsSP(Push.Inputs[0]) || !Push.Inputs[1].isConst() ||
        Push.Inputs[1].ConstVal != uint64_t(Word))
      return false;
    SP = Push.Inputs[0];
  }
  return true;
}

void collectCallArgsX86(const CallArgScan &Scan, const MedBlock &Block,
                        std::vector<ExprPtr> &Found,
                        std::vector<ExprPtr> &Args) {
  const BinaryFormat Format =
      Scan.Image ? Scan.Image->abiFormat() : BinaryFormat::Unknown;
  const size_t RegisterPositions =
      Scan.TRI->integerArgumentLayout(Format).Registers.size();
  // Where no outgoing area is reserved, the stack arguments are pushed, or
  // stored at the stack pointer the call is made with, one slot each past
  // the register positions.  Each push is at offset 0 from the stack pointer
  // it is made with, so the spilled-store scan sees only the last; place
  // every store by its offset from the call's stack pointer instead, as far
  // as the callee's summary says it reads.  The spilled-store scan numbers
  // the slots from the last register argument found, though a callee that
  // reads fewer registers (a record passed in memory) still takes its stack
  // arguments past every register position, and it takes a store to the
  // caller's own frame for one; its placements then give way to these.
  const bool ReservedArea =
      Scan.Convention && Scan.Convention->ReservedOutgoingArea;
  const bool SlotsByCallOffset =
      Scan.TheArch == Arch::X64 && !ReservedArea &&
      (Scan.CallStackOffsetOf ||
       (Scan.CallStackEntryOffset && Scan.EntryOffsetOf)) &&
      Scan.CalleeStackArgs > static_cast<int>(RegisterPositions);
  const std::vector<ExprPtr> RegisterArgs = Found;
  // The slots a store of \p Width bytes fills from argument position
  // \p Position on.  One that ends inside a slot, the ten bytes of an x87
  // long double, fills them only for a callee in this image that reads them
  // all, whose parameters are its slots; an import may take it whole.
  auto slotsFilled = [&](int64_t Width, int64_t Position, int64_t SlotBytes) {
    const int64_t Slots = (Width + SlotBytes - 1) / SlotBytes;
    if (Slots <= 1 || Width % SlotBytes == 0)
      return std::max<int64_t>(Slots, 1);
    return Scan.CalleeInImage && Position + Slots <= Scan.CalleeStackArgs
               ? Slots
               : 1;
  };
  collectSpilledStackArgs(Scan, Found);
  if (SlotsByCallOffset && !Scan.TailJump && Scan.CalleeRegisterArgs >= 0)
    Found = RegisterArgs;
  // The stores before the call, latest first, until an earlier call: a
  // callee-saved register's entry value stored there is a prologue save,
  // and a value computed into one is an argument (clang -O0 keeps them in
  // EBX, ESI and EDI).  \p Take returns false to stop.
  auto stores = [&](auto &&Take) {
    auto walk = [&](const std::vector<MedOp> &Ops, int Before) {
      for (int J = Before; J >= 0; --J) {
        const MedOp &Prev = Ops[static_cast<size_t>(J)];
        if (endsCallSetup(Prev))
          return true;
        if (Prev.Opcode != NdOp::STORE || Prev.NumInputs < 2 ||
            Prev.MemoryAddressSpace != NdMemoryAddressSpace::Default)
          continue;
        if (isIncomingRegisterSave(*Scan.TRI, Format, Prev.Inputs[1],
                                   Scan.Function))
          continue;
        if (Scan.IsPcRootedStore && Scan.IsPcRootedStore(Prev))
          continue;
        if (!Take(Prev))
          return false;
      }
      return true;
    };
    if (Scan.Ops && !walk(*Scan.Ops, static_cast<int>(Scan.CallIdx) - 1))
      return;
    for (const auto &W : Scan.ExtraWindows)
      if (W.Ops && !walk(*W.Ops, W.Before))
        return;
  };
  bool PlacedByCallOffset = false;
  if (SlotsByCallOffset) {
    const int64_t SlotBytes = static_cast<int64_t>(Scan.TRI->PointerSize);
    const int64_t StackSlots =
        Scan.CalleeStackArgs - static_cast<int64_t>(RegisterPositions);
    stores([&](const MedOp &Store) {
      std::optional<int64_t> Above;
      if (Scan.CallStackOffsetOf)
        Above = Scan.CallStackOffsetOf(Store.Inputs[0]);
      else if (const auto Entry = Scan.EntryOffsetOf(Store.Inputs[0]))
        Above = *Entry - *Scan.CallStackEntryOffset;
      if (!Above || *Above < 0)
        return true;
      const int64_t Offset = *Above;
      if (Offset % SlotBytes != 0 || Offset / SlotBytes >= StackSlots)
        return true;
      // A wider store, a 16-byte copy of a by-value record or a 10-byte x87
      // long double, fills one slot per pointer width it reaches, each with
      // its own bytes.
      const int64_t Bytes = Store.Inputs[1].Size;
      const int64_t Covered = slotsFilled(
          Bytes, static_cast<int64_t>(RegisterPositions) + Offset / SlotBytes,
          SlotBytes);
      for (int64_t J = 0; J < Covered; ++J) {
        const size_t K =
            RegisterPositions + static_cast<size_t>(Offset / SlotBytes + J);
        if (Offset / SlotBytes + J >= StackSlots || K >= Found.size() ||
            Found[K])
          continue;
        ExprPtr Value = Scan.ToExpr(Store.Inputs[1]);
        if (Covered > 1)
          Value = slotPiece(std::move(Value), Bytes, J * SlotBytes, SlotBytes);
        Found[K] = std::move(Value);
        PlacedByCallOffset = true;
      }
      return true;
    });
    // A push can dominate the call without belonging to its block or a
    // linear predecessor window. Ask the ABI scan for common whole words
    // only where the local scan left a measured stack position empty.
    if (Format == BinaryFormat::ELF && Scan.CalleeInImage &&
        Scan.CalleeRegisterArgs >= 0 && !Scan.HeaderVariadic &&
        !Scan.TailJump && Scan.Function && Scan.CallStackOffsetOf &&
        !Block.Preds.empty() &&
        Block.Ops[Scan.CallIdx].CalleeVariadicRegisterFrom < 0 &&
        static_cast<size_t>(Scan.CalleeStackArgs) <= Found.size() &&
        std::find(Found.begin() + RegisterPositions,
                  Found.begin() + Scan.CalleeStackArgs,
                  nullptr) != Found.begin() + Scan.CalleeStackArgs) {
      for (const auto &[Offset, Value] : reachingDirectCallStores(
               *Scan.Function, Block, Scan.CallIdx, *Scan.Image, StackSlots,
               Scan.CallStackOffsetOf)) {
        auto &Slot = Found[RegisterPositions + Offset / SlotBytes];
        if (!Slot && Value.Size == SlotBytes) {
          Slot = Scan.ToExpr(Value);
          PlacedByCallOffset = true;
        }
      }
    }
  }
  // A summarized callee reads no stack slot past the last one its body, or
  // a tail call it makes, reads: an outgoing-area store beyond that belongs
  // to another call or is a local.
  if (!Scan.HeaderVariadic && Scan.Convention &&
      Scan.Convention->StackArgumentSummary && Scan.CalleeRegisterArgs >= 0 &&
      Scan.CalleeStackArgs >= 0) {
    const int FirstStackArg = static_cast<int>(RegisterPositions);
    for (size_t K = std::max(FirstStackArg, Scan.CalleeStackArgs);
         K < Found.size(); ++K)
      Found[K] = nullptr;
  }
  // A tail jump leaves its own incoming stack arguments in place, so a slot
  // the callee reads (a position below its CalleeStackArgs) that the body
  // did not store passes the parameter there.  Stack positions start past
  // the register ones, or past those used where they follow the used
  // registers (i386).
  const int FirstStackPosition =
      Scan.Convention && Scan.Convention->StackArgumentsFollowUsedRegisters
          ? Scan.FirstStackSlot
          : static_cast<int>(RegisterPositions);
  bool ForwardedStackSlots = false;
  if (Scan.TailJump && Scan.OwnStackParam)
    for (int K = FirstStackPosition;
         K < Scan.CalleeStackArgs && K < static_cast<int>(Found.size()); ++K)
      if (!Found[K]) {
        Found[K] = Scan.OwnStackParam(K);
        ForwardedStackSlots |= Found[K] != nullptr;
      }
  // With positional slots a stack argument means every register argument is
  // passed, even the ones this block did not write (a pass-through of the
  // caller's own).  So does one placed past every register position: the
  // callee's parameters keep a place for each register it does not read
  // (detectStackParams).
  if (Scan.Convention &&
      (Scan.Convention->PositionalArgumentSlots || PlacedByCallOffset ||
       ForwardedStackSlots) &&
      Scan.ReachingRegArg &&
      std::any_of(Found.begin() + std::min(RegisterPositions, Found.size()),
                  Found.end(), [](const ExprPtr &E) { return E != nullptr; }))
    for (int K = 0; K < static_cast<int>(RegisterPositions) &&
                    K < static_cast<int>(Found.size());
         ++K)
      if (!Found[K]) {
        // A slot the callee does not read still occupies its position.  A
        // direct callee whose summary gave the register arguments reads none
        // past them, so a stale or unknown value the caller left there
        // cannot be observed; a dispatcher's count only says which registers
        // the caller set, and this function's own parameter still passes
        // through as an untouched forwarder's does.
        const bool Unread = Scan.CalleeRegisterArgs >= 0 &&
                            K >= Scan.CalleeRegisterArgs &&
                            (*Scan.Ops)[Scan.CallIdx].Opcode == NdOp::CALL &&
                            !(Scan.IsOwnParameter && Scan.IsOwnParameter(K));
        if (!Unread)
          Found[K] = Scan.ReachingRegArg(K);
        if (!Found[K])
          Found[K] = HighExpr::makeConst(0, 8);
      }
  for (int K = 0; K < Scan.MaxArgs; ++K) {
    if (!Found[K])
      break;
    Args.push_back(Found[K]);
  }
  if (Scan.TheArch != Arch::X86 || Scan.TailJump)
    return;

  // Every i386 `push` stores at the current ESP, so the spilled-slot scan
  // sees StackOff 0 for each of them and keeps only the last push (arg0).
  // Walk STORE values backward (last push is arg0). Call-only IP-map splits
  // leave the earlier pushes in ExtraWindows.  Every store counts toward
  // replacing the arguments below; the arguments leave out those that can
  // be none (IsNoArgumentStore), such as a local written between two pushes
  // or GCC's `mov [esp+N]` stores (MinGW's `mov [ebp-0xc], 0` beside them).
  //
  // With the stack pointer the call is made with known, a store's slot is
  // its offset from it instead: a push, a `mov [esp+N]` in any order, or
  // clang -O0's store through a copy of ESP, also in a frame realigned by
  // `and esp, -16`, where only the alignment relates the two.  A slot below
  // it (a get-PC push the code popped again) or past the callee's arguments
  // holds none.
  //
  // Stores outnumbering the arguments found make a cdecl call, whose ECX
  // and EDX written before it are scratch (clang -O0 loads a value there
  // before storing it).  So does a store wider than a slot, such as a long
  // double's `fstp tbyte`, to a callee in this image that reads more slots
  // than there are arguments: it passes the argument of each slot it fills.
  const int64_t SlotBytes = static_cast<int64_t>(Scan.TRI->PointerSize);
  // A summarized callee, such as an import its prototype describes, reads
  // no stack slot past its count: a store beyond is a local of this
  // function or another call's.
  const int64_t StackSlots =
      !Scan.HeaderVariadic && Scan.Convention &&
              Scan.Convention->StackArgumentSummary &&
              Scan.CalleeRegisterArgs >= 0 &&
              Scan.CalleeStackArgs >= Scan.CalleeRegisterArgs
          ? Scan.CalleeStackArgs - Scan.CalleeRegisterArgs
          : Scan.MaxArgs;
  size_t StoreCount = 0;
  bool WideStore = false;
  stores([&](const MedOp &Store) {
    WideStore |= Store.Inputs[1].Size > SlotBytes;
    return ++StoreCount < static_cast<size_t>(Scan.MaxArgs);
  });
  if (StoreCount <= Args.size() &&
      !(WideStore && Scan.CalleeInImage &&
        Scan.CalleeStackArgs > static_cast<int>(Args.size())))
    return;
  if (Scan.CallStackOffsetOf) {
    std::vector<ExprPtr> Slots(static_cast<size_t>(Scan.MaxArgs));
    stores([&](const MedOp &Store) {
      const std::optional<int64_t> Above =
          Scan.CallStackOffsetOf(Store.Inputs[0]);
      if (!Above || *Above < 0)
        return true;
      const int64_t Offset = *Above;
      if (Offset % SlotBytes != 0)
        return true;
      // A store wider than a slot, clang's `movsd [esp], xmm0` copying an
      // eight-byte structure or an x87 `fstp tbyte`, fills each slot it
      // reaches with its piece.
      const int64_t Width = Store.Inputs[1].Size;
      const int64_t Pieces = slotsFilled(Width, Offset / SlotBytes, SlotBytes);
      for (int64_t Piece = 0; Piece < Pieces; ++Piece) {
        const int64_t Index = Offset / SlotBytes + Piece;
        if (Index >= Scan.MaxArgs || Index >= StackSlots)
          break;
        ExprPtr &Slot = Slots[static_cast<size_t>(Index)];
        if (Slot)
          continue;
        ExprPtr Value = Scan.ToExpr(Store.Inputs[1]);
        if (Pieces > 1) {
          if (!Value->Type || Value->Type->Kind != NdTypeKind::Int)
            Value = HighExpr::makeBitCast(
                Value, NdType::makeInt(static_cast<uint16_t>(Width), false));
          Value =
              slotPiece(std::move(Value), Width, Piece * SlotBytes, SlotBytes);
        }
        Slot = std::move(Value);
      }
      return true;
    });
    size_t Placed = 0;
    while (Placed < Slots.size() && Slots[Placed])
      ++Placed;
    if (Placed) {
      for (size_t K = 0; K < Placed && K < Found.size(); ++K)
        Found[K] = Slots[K];
      Args.assign(Slots.begin(), Slots.begin() + Placed);
      return;
    }
  }

  std::vector<ExprPtr> Pushed, Arguments;
  auto walkPushes = [&](const std::vector<MedOp> &Ops, int Before) {
    for (int J = Before; J >= 0; --J) {
      const MedOp &Prev = Ops[static_cast<size_t>(J)];
      if (endsCallSetup(Prev))
        break;
      if (Prev.Opcode != NdOp::STORE || Prev.NumInputs < 2 ||
          Prev.MemoryAddressSpace != NdMemoryAddressSpace::Default)
        continue;
      if (isIncomingRegisterSave(*Scan.TRI, Format, Prev.Inputs[1],
                                 Scan.Function))
        continue;
      if (Scan.IsPcRootedStore && Scan.IsPcRootedStore(Prev))
        continue;
      // The slot placement above found no first argument.  A store the stack
      // pointer the call is made with places below that pointer was popped
      // again (the get-PC push); two slots or more above it, past the empty
      // first slot, it is a local of the frame (clang -O0's spill of an
      // argument or of the GOT address, `mov [esp+0x28], esi`).  Neither is
      // a push.  One slot up it may be the second argument, after a first
      // the code never stored.
      if (Scan.CallStackOffsetOf)
        if (const std::optional<int64_t> Above =
                Scan.CallStackOffsetOf(Prev.Inputs[0]);
            Above && (*Above < 0 || *Above >= 2 * SlotBytes))
          continue;
      ExprPtr Value = Scan.ToExpr(Prev.Inputs[1]);
      if (!Scan.IsNoArgumentStore || !Scan.IsNoArgumentStore(Prev.Inputs[0]))
        Arguments.push_back(Value);
      Pushed.push_back(std::move(Value));
      if (static_cast<int>(Pushed.size()) == Scan.MaxArgs)
        return;
    }
  };
  if (Scan.Ops)
    walkPushes(*Scan.Ops, static_cast<int>(Scan.CallIdx) - 1);
  if (static_cast<int>(Pushed.size()) < Scan.MaxArgs)
    for (const auto &W : Scan.ExtraWindows)
      if (W.Ops) {
        walkPushes(*W.Ops, W.Before);
        if (static_cast<int>(Pushed.size()) == Scan.MaxArgs)
          break;
      }
  if (Pushed.size() <= Args.size())
    return;
  if (static_cast<int64_t>(Arguments.size()) > StackSlots)
    Arguments.resize(static_cast<size_t>(StackSlots));
  for (size_t K = 0; K < Pushed.size() && K < Found.size(); ++K)
    Found[K] = K < Arguments.size() ? Arguments[K] : nullptr;
  Args = std::move(Arguments);
}

/// i386 cdecl and stdcall push their arguments, and a block boundary between
/// the pushes and a call alone in its block leaves them in its predecessor.
/// ECX and EDX there are not arguments.
extern const CallArgPolicy I386CallArgPolicy;
const CallArgPolicy I386CallArgPolicy = {
    .TheArch = Arch::X86,
    .ReadsPredecessorWindow = true,
};

} // namespace call_args_detail
} // namespace neverd
