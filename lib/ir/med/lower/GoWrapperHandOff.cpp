//===- GoWrapperHandOff.cpp - A Go wrapper's recover() hand-off -----------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// The prologue Go's assembler gives a compiler wrapper of Go 1.25 and
/// earlier: on x86-64 (cmd/internal/obj/x86, R14 the goroutine)
///
///     MOVQ  g_panic(R14), R12
///     TESTQ R12, R12
///     JNE   checkargp
///   end: ...
///   checkargp:
///     LEAQ  (framesize+8)(SP), R13
///     CMPQ  panic_argp(R12), R13
///     JNE   end
///     MOVQ  SP, panic_argp(R12)
///     JMP   end
///
/// and on arm64 (cmd/internal/obj/arm64, R28 the goroutine)
///
///     MOVD  g_panic(R28), R16
///     CBNZ  R16, checkargp
///   end: ...
///   checkargp:
///     MOVD  panic_argp(R16), R17
///     ADD   $(framesize+8), RSP, R20
///     CMP   R17, R20
///     BNE   end
///     ADD   $8, RSP, R20
///     MOVD  R20, panic_argp(R16)
///     B     end
///
//===----------------------------------------------------------------------===//

#include "GoWrapperHandOff.h"

#include "neverd/ir/med/MedIR.h"

#include "llvm/ADT/STLExtras.h"

#include <optional>

namespace neverd {

namespace {

/// Whether \p Def writes some of the storage \p Value names.
bool writes(const MedOp &Def, const MedVar &Value) {
  const MedVar &Out = Def.Output;
  if (!Out.Size || Out.Kind != Value.Kind)
    return false;
  if (Value.Kind == MedVar::Reg || Value.Kind == MedVar::Flag)
    return Out.RegOff < Value.RegOff + Value.Size &&
           Value.RegOff < Out.RegOff + Out.Size;
  return Out.Id == Value.Id;
}

/// The operation of \p Block that last writes \p Value before Ops[End], and
/// its position: none where none does, or where the last write is to part of
/// it only. A temporary lives within the instruction that uses it, which
/// writes it of one width alone.
const MedOp *definedBefore(const MedBlock &Block, size_t End,
                           const MedVar &Value, size_t &At) {
  for (size_t I = End; I-- > 0;) {
    const MedOp &Def = Block.Ops[I];
    if (Value.Kind == MedVar::Temp && Def.Addr != Block.Ops[End].Addr)
      return nullptr;
    if (!writes(Def, Value))
      continue;
    if (Def.Output.Size != Value.Size ||
        ((Value.Kind == MedVar::Reg || Value.Kind == MedVar::Flag) &&
         Def.Output.RegOff != Value.RegOff))
      return nullptr;
    At = I;
    return &Def;
  }
  return nullptr;
}

bool isZero(const MedVar &Value) {
  return Value.isConst() && Value.ConstVal == 0;
}

/// Whether \p Value, before Ops[End] of \p Block, is \p Offset past what the
/// register \p Goroutine held on entry, which Go's code never writes.
bool goroutineField(const MedBlock &Block, size_t End, const MedVar &Value,
                    uint64_t Goroutine, uint64_t Offset) {
  size_t At = 0;
  const MedOp *Def = definedBefore(Block, End, Value, At);
  if (!Def)
    return Value.Kind == MedVar::Reg && Value.RegOff == Goroutine &&
           Offset == 0 && llvm::none_of(Block.Ops, [&](const MedOp &Op) {
             return writes(Op, Value);
           });
  if (Def->Opcode == NdOp::COPY && Def->NumInputs == 1)
    return goroutineField(Block, At, Def->Inputs[0], Goroutine, Offset);
  if (Def->Opcode == NdOp::INT_ADD && Def->NumInputs == 2)
    for (unsigned I = 0; I < 2; ++I)
      if (const MedVar &By = Def->Inputs[1 - I];
          By.isConst() && By.ConstVal <= Offset)
        return goroutineField(Block, At, Def->Inputs[I], Goroutine,
                              Offset - By.ConstVal);
  return false;
}

/// The load of \p Block that gives \p Value its word before Ops[End], where
/// it loads the goroutine's panic, through copies.
MedOp *panicLoad(MedBlock &Block, size_t End, const MedVar &Value,
                 uint64_t Goroutine, uint64_t PanicOffset) {
  size_t At = 0;
  const MedOp *Def = definedBefore(Block, End, Value, At);
  if (!Def)
    return nullptr;
  if (Def->Opcode == NdOp::COPY && Def->NumInputs == 1 &&
      Def->Inputs[0].Size == Value.Size)
    return panicLoad(Block, At, Def->Inputs[0], Goroutine, PanicOffset);
  if (Def->Opcode != NdOp::LOAD || Def->NumInputs != 1 ||
      Def->MemoryAddressSpace != NdMemoryAddressSpace::Default ||
      !goroutineField(Block, At, Def->Inputs[0], Goroutine, PanicOffset))
    return nullptr;
  return &Block.Ops[At];
}

/// Where \p Condition, before Ops[End] of \p Block, holds exactly when the
/// goroutine's panic is not nil: the load of the panic, and the register
/// that holds it.
struct PanicTest {
  MedOp *Load = nullptr;
  MedVar Record;
};
std::optional<PanicTest> panicTest(MedBlock &Block, size_t End,
                                   const MedVar &Condition, bool Negated,
                                   uint64_t Goroutine, uint64_t PanicOffset) {
  size_t At = 0;
  const MedOp *Def = definedBefore(Block, End, Condition, At);
  if (!Def)
    return std::nullopt;
  if (Def->Opcode == NdOp::BOOL_NOT && Def->NumInputs == 1)
    return panicTest(Block, At, Def->Inputs[0], !Negated, Goroutine,
                     PanicOffset);
  // `CBNZ R16` tests the record, `TESTQ R12, R12; JNE` the zero flag of
  // the record's AND with itself.
  if ((Def->Opcode != NdOp::INT_NOTEQUAL || Negated) &&
      (Def->Opcode != NdOp::INT_EQUAL || !Negated))
    return std::nullopt;
  if (Def->NumInputs != 2 ||
      !(isZero(Def->Inputs[0]) || isZero(Def->Inputs[1])))
    return std::nullopt;
  MedVar Record = isZero(Def->Inputs[1]) ? Def->Inputs[0] : Def->Inputs[1];
  size_t RecordAt = At;
  if (size_t AndAt = 0;
      const MedOp *And = definedBefore(Block, At, Record, AndAt)) {
    if (And->Opcode == NdOp::INT_AND && And->NumInputs == 2 &&
        And->Inputs[0] == And->Inputs[1] &&
        And->Inputs[0].Kind == MedVar::Reg) {
      Record = And->Inputs[0];
      RecordAt = AndAt;
    }
  }
  if (Record.Kind != MedVar::Reg)
    return std::nullopt;
  MedOp *Load = panicLoad(Block, RecordAt, Record, Goroutine, PanicOffset);
  if (!Load)
    return std::nullopt;
  return PanicTest{Load, Record};
}

/// Whether \p Value, before Ops[End] of \p Block, is the register \p Record
/// as the block was entered.
bool recordAsEntered(const MedBlock &Block, size_t End, const MedVar &Value,
                     const MedVar &Record) {
  size_t At = 0;
  if (const MedOp *Def = definedBefore(Block, End, Value, At))
    return Def->Opcode == NdOp::COPY && Def->NumInputs == 1 &&
           recordAsEntered(Block, At, Def->Inputs[0], Record);
  return Value.Kind == MedVar::Reg && Value.RegOff == Record.RegOff &&
         Value.Size == Record.Size;
}

/// Whether \p Block only compares or moves the panic's argument pointer, the
/// first word of the record the register \p Record holds: it calls nothing,
/// leaves the register as it was, and reads and writes memory only through
/// the register, whose first word alone it stores.
bool handsOffArgumentPointer(const MedBlock &Block, const MedVar &Record) {
  if (!Block.Phis.empty() || !Block.ExceptionalSuccs.empty() ||
      !Block.ExceptionalPreds.empty() || Block.Ops.empty())
    return false;
  for (size_t I = 0; I < Block.Ops.size(); ++I) {
    const MedOp &Op = Block.Ops[I];
    if (writes(Op, Record))
      return false;
    switch (Op.Opcode) {
    case NdOp::LOAD:
    case NdOp::STORE:
      if (Op.NumInputs < 1 ||
          Op.MemoryAddressSpace != NdMemoryAddressSpace::Default ||
          !recordAsEntered(Block, I, Op.Inputs[0], Record))
        return false;
      break;
    case NdOp::BRANCH:
    case NdOp::COND_BR:
      if (I + 1 != Block.Ops.size())
        return false;
      break;
    case NdOp::CALL:
    case NdOp::INDIR_CALL:
    case NdOp::INDIR_BR:
    case NdOp::RETURN:
    case NdOp::INTRINSIC:
      return false;
    default:
      break;
    }
  }
  return true;
}

} // namespace

bool elideGoWrapperPanicHandOff(MedFunc &Func, uint64_t Goroutine,
                                uint64_t PanicOffset) {
  const auto At = [&](va_t Start) -> MedBlock * {
    const auto Found = llvm::find_if(Func.Blocks, [&](const MedBlock &Block) {
      return Block.StartAddr == Start;
    });
    return Found == Func.Blocks.end() ? nullptr : &*Found;
  };
  for (MedBlock &Test : Func.Blocks) {
    if (Test.Ops.empty() || Test.Succs.size() != 2)
      continue;
    MedOp &Branch = Test.Ops.back();
    if (Branch.Opcode != NdOp::COND_BR || Branch.NumInputs != 2 ||
        !Branch.Inputs[0].isConst())
      continue;
    const std::optional<PanicTest> Found =
        panicTest(Test, Test.Ops.size() - 1, Branch.Inputs[1],
                  /*Negated=*/false, Goroutine, PanicOffset);
    if (!Found)
      continue;
    // The body the test falls into where no panic is running, and the blocks
    // the test enters where one is: the comparison, and the move it falls
    // into, each entering the body or the move alone.
    MedBlock *Body = At(Test.EndAddr);
    MedBlock *Compare = At(Branch.Inputs[0].ConstVal);
    if (!Body || !Compare || Body == Compare || Body == &Test ||
        Compare == &Test || Compare->Preds != std::vector<int>{Test.Id})
      return false;
    MedBlock *Move = At(Compare->EndAddr);
    if (!Move || Move->Preds != std::vector<int>{Compare->Id} ||
        Move->Succs != std::vector<int>{Body->Id} ||
        !llvm::is_contained(Compare->Succs, Move->Id) ||
        llvm::any_of(Compare->Succs,
                     [&](int Id) { return Id != Body->Id && Id != Move->Id; }))
      return false;
    if (!handsOffArgumentPointer(*Compare, Found->Record) ||
        !handsOffArgumentPointer(*Move, Found->Record) ||
        llvm::count_if(
            Move->Ops,
            [](const MedOp &Op) { return Op.Opcode == NdOp::STORE; }) != 1 ||
        llvm::any_of(Compare->Ops,
                     [](const MedOp &Op) { return Op.Opcode == NdOp::STORE; }))
      return false;
    // The panic reads as nil, and the test enters the body ...
    MedOp &Load = *Found->Load;
    const MedVar Nil = MedVar::makeConst(0, Load.Output.Size);
    Load.Opcode = NdOp::COPY;
    Load.NumInputs = 0;
    Load.addInput(Nil);
    const MedVar Target =
        MedVar::makeConst(Body->StartAddr, Branch.Inputs[0].Size);
    Branch.Opcode = NdOp::BRANCH;
    Branch.NumInputs = 0;
    Branch.addInput(Target);
    Test.Succs = {Body->Id};
    // ... alone: block ids are positions, so the comparison and the move are
    // emptied, as simplifyCfg empties a block, for its renumbering to drop.
    llvm::erase(Body->Preds, Compare->Id);
    llvm::erase(Body->Preds, Move->Id);
    for (MedBlock *Gone : {Compare, Move}) {
      Gone->Ops.clear();
      Gone->Phis.clear();
      Gone->Succs.clear();
      Gone->Preds.clear();
    }
    return true;
  }
  return false;
}

} // namespace neverd
