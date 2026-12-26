//===- PipelineResultSources.cpp - What returns find ----------------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//

#include "PipelineResultSources.h"

#include "neverd/ir/TargetRegInfo.h"
#include "neverd/ir/low/CallRegisterEffects.h"
#include "neverd/ir/low/ImportCallee.h"
#include "neverd/ir/low/LowIR.h"
#include "neverd/ir/med/MedByteDemand.h"
#include "neverd/ir/med/MedDynamicStack.h"
#include "neverd/loader/BinaryImage.h"

#include "llvm/ADT/STLExtras.h"

#include <algorithm>
#include <map>
#include <set>
#include <unordered_map>

namespace neverd {

bool onlyViewsRegister(const MedOp &Op, uint64_t Register) {
  if (!Op.NumInputs || !isRegisterValue(Op.Inputs[0], Register))
    return false;
  const MedVar &From = Op.Inputs[0];
  if (Op.Output == From)
    return true;
  switch (Op.Opcode) {
  case NdOp::SUBBYTES:
    return Op.NumInputs == 2 && Op.Inputs[1].isConst() &&
           Op.Inputs[1].ConstVal == 0;
  case NdOp::COPY:
  case NdOp::INT_ZEXT:
    return From.Size >= kEightbyteBytes;
  default:
    return false;
  }
}

LastWrites lastWrites(const MedFunc &Func, uint64_t Register,
                      const TargetRegInfo &TRI) {
  LastWrites Found;
  std::map<int, const MedBlock *> Blocks;
  std::vector<std::pair<const MedBlock *, size_t>> Work;
  for (const MedBlock &Block : Func.Blocks) {
    Blocks.emplace(Block.Id, &Block);
    for (size_t I = 0; I < Block.Ops.size(); ++I)
      if (Block.Ops[I].Opcode == NdOp::RETURN)
        Work.emplace_back(&Block, I);
  }
  const auto Writes = [&](const MedOp &Op) {
    const auto Is = [&](const MedVar &Value) {
      return isRegisterValue(Value, Register);
    };
    if (Is(Op.Output))
      return !onlyViewsRegister(Op, Register);
    return llvm::any_of(Op.IntrinsicOutputs, Is) ||
           (isMedCall(Op) &&
            !callPreservesRegisterBytes(TRI.TheArch, Op.CallPreservedGPRs,
                                        Register, kEightbyteBytes));
  };
  std::set<int> Seen;
  while (!Work.empty()) {
    const auto [Block, Before] = Work.back();
    Work.pop_back();
    const MedOp *Last = nullptr;
    for (size_t I = Before; I-- > 0 && !Last;)
      if (Writes(Block->Ops[I]))
        Last = &Block->Ops[I];
    if (Last) {
      if (!llvm::is_contained(Found.Ops, Last))
        Found.Ops.push_back(Last);
      continue;
    }
    Found.FromEntry |= Block->Preds.empty();
    for (const int Pred : Block->Preds)
      if (const auto From = Blocks.find(Pred);
          From != Blocks.end() && Seen.insert(Pred).second)
        Work.emplace_back(From->second, From->second->Ops.size());
  }
  return Found;
}

namespace {

/// Finds in a function's instructions what reads a register.
class InstructionReads {
public:
  /// \p Func may be null, for a function without LowIR, which shows none.
  InstructionReads(const LowFunc *Func, uint64_t Register)
      : Register(Register) {
    if (Func)
      for (const LowBlock &Block : Func->Blocks) {
        Blocks.emplace(Block.Id, &Block);
        for (size_t I = 0; I < Block.Ops.size(); ++I)
          After[Block.Ops[I].Addr] = {&Block, I + 1};
      }
  }

  /// Whether an instruction reads the low eightbyte the one at \p Write left
  /// in the register.  A call and a return, whose reads LowIR does not name,
  /// end the search.
  bool past(va_t Write) const;

private:
  using Place = std::pair<const LowBlock *, size_t>;

  bool overlaps(uint64_t Offset, uint64_t Size) const {
    return Offset < Register + kEightbyteBytes && Register < Offset + Size;
  }
  bool reads(const LowOp &Op) const;

  uint64_t Register;
  std::unordered_map<int, const LowBlock *> Blocks;
  /// Where each instruction ends.
  std::unordered_map<va_t, Place> After;
};

bool InstructionReads::reads(const LowOp &Op) const {
  // `xorps %xmm0, %xmm0` takes nothing from the register.
  if ((Op.Opcode == NdOp::INT_XOR || Op.Opcode == NdOp::INT_SUB) &&
      Op.NumInputs == 2 && Op.Inputs[0] == Op.Inputs[1])
    return false;
  for (uint8_t I = 0; I < Op.NumInputs; ++I) {
    const NdVar &From = Op.Inputs[I];
    if (!From.isReg())
      continue;
    uint64_t Offset = 0, Size = From.Size;
    if (I == 0 && Op.Opcode == NdOp::SUBBYTES && Op.NumInputs == 2 &&
        Op.Inputs[1].isConst()) {
      Offset = Op.Inputs[1].Offset;
      Size = Op.Output.Size;
      // All above a scalar is what the next scalar operation keeps.
      if (Offset && Offset + Size == From.Size)
        continue;
    }
    if (overlaps(From.Offset + Offset, Size))
      return true;
  }
  return false;
}

bool InstructionReads::past(va_t Write) const {
  const auto Begin = After.find(Write);
  if (Begin == After.end())
    return false;
  std::vector<Place> Work{Begin->second};
  std::set<int> Seen;
  while (!Work.empty()) {
    const auto [Block, From] = Work.back();
    Work.pop_back();
    bool Holds = true;
    for (size_t I = From; I < Block->Ops.size() && Holds; ++I) {
      const LowOp &Op = Block->Ops[I];
      if (Op.Opcode == NdOp::CALL || Op.Opcode == NdOp::INDIR_CALL ||
          Op.Opcode == NdOp::RETURN) {
        Holds = false;
        continue;
      }
      if (reads(Op))
        return true;
      Holds = !Op.Output.isReg() || Op.Output.Offset > Register ||
              Op.Output.Offset + Op.Output.Size < Register + kEightbyteBytes;
    }
    if (Holds)
      for (const int Next : Block->Succs)
        if (const auto To = Blocks.find(Next);
            To != Blocks.end() && Seen.insert(Next).second)
          Work.emplace_back(To->second, 0);
  }
  return false;
}

/// Whether something but the return itself reads what \p Write leaves in the
/// register at \p Register, directly or in a narrower view of the register
/// the write extends: `add %ecx, %eax` lifts as a 32-bit sum and its
/// extension, and `movd %eax, %xmm0` reads the sum.  Copy propagation hides a
/// read in the value that was written: `movaps (%rdi), %xmm0; movaps %xmm0,
/// (%rsi)` stores what was loaded, and a cleared register is a constant.  So
/// \p Instructions are asked too.
bool readElsewhere(const MedByteDemand &Demand,
                   const MedValueMap<const MedOp *> &Definitions,
                   const InstructionReads &Instructions, const MedOp *Write,
                   uint64_t Register) {
  if (Instructions.past(Write->Addr))
    return true;
  std::set<const MedOp *> Seen;
  while (Write && Seen.insert(Write).second) {
    if (Demand.reads(Write->Output))
      return true;
    const bool View =
        Write->NumInputs && isRegisterValue(Write->Inputs[0], Register) &&
        (Write->Opcode == NdOp::INT_ZEXT || Write->Opcode == NdOp::COPY ||
         Write->Opcode == NdOp::SUBBYTES);
    if (!View)
      return false;
    if (Demand.reads(Write->Inputs[0]))
      return true;
    Write = Definitions.lookup(medValueKey(Write->Inputs[0]));
  }
  return false;
}

/// The operation that computes each value of \p Func.
MedValueMap<const MedOp *> definitionsOf(const MedFunc &Func) {
  MedValueMap<const MedOp *> Definitions;
  for (const MedBlock &Block : Func.Blocks)
    for (const MedOp &Op : Block.Ops)
      if (Op.Output.Size && !Op.Output.isConst())
        Definitions.try_emplace(medValueKey(Op.Output), &Op);
  return Definitions;
}

} // namespace

bool leavesItsOwnInteger(const MedFunc &Func, const LowFunc *Instructions,
                         const TargetRegInfo &TRI) {
  const LastWrites Writes = lastWrites(Func, TRI.IntReturnReg, TRI);
  if (Writes.Ops.empty() || Writes.FromEntry ||
      llvm::any_of(Writes.Ops, [&](const MedOp *Op) {
        return isMedCall(*Op) || !isRegisterValue(Op->Output, TRI.IntReturnReg);
      }))
    return false;
  MedByteDemand Demand(TRI, /*OtherRegistersRead=*/false);
  for (const MedBlock &Block : Func.Blocks) {
    for (const PhiNode &Phi : Block.Phis)
      Demand.define(Phi);
    for (const MedOp &Op : Block.Ops)
      if (Op.Opcode != NdOp::RETURN)
        Demand.define(Op);
  }
  // No RETURN names the float a caller reads.  An integer the function turns
  // into it (`movd %eax, %xmm0; ret`) is not left for the caller.
  for (const MedOp *Op : lastWrites(Func, TRI.FPReturnReg, TRI).Ops)
    if (!isMedCall(*Op) && isRegisterValue(Op->Output, TRI.FPReturnReg))
      Demand.need(Op->Output, medBytesOf(Op->Output));
  Demand.settle();
  const MedValueMap<const MedOp *> Definitions = definitionsOf(Func);
  const InstructionReads Reads(Instructions, TRI.IntReturnReg);
  return llvm::none_of(Writes.Ops, [&](const MedOp *Op) {
    return readElsewhere(Demand, Definitions, Reads, Op, TRI.IntReturnReg);
  });
}

bool computesUpperHalf(const MedFunc &Func, uint64_t Register,
                       const TargetRegInfo &TRI) {
  MedValueMap<const MedOp *> Operations;
  MedValueMap<const PhiNode *> Joins;
  for (const MedBlock &Block : Func.Blocks) {
    for (const PhiNode &Phi : Block.Phis)
      Joins.try_emplace(medValueKey(Phi.Output), &Phi);
    for (const MedOp &Op : Block.Ops)
      if (Op.Output.Size && !Op.Output.isConst())
        Operations.try_emplace(medValueKey(Op.Output), &Op);
  }
  MedDynamicStackLookups Frame;
  Frame.Func = &Func;
  Frame.StackPointer = TRI.StackPointer;
  Frame.Definition = [&](const MedVar &Value) {
    return Operations.lookup(medValueKey(Value));
  };
  Frame.Phi = [&](const MedVar &Value) {
    return Joins.lookup(medValueKey(Value));
  };
  // Four bytes of a value, by where in it they begin.
  std::vector<std::pair<MedVar, uint64_t>> Work;
  std::set<std::pair<MedValueKey, uint64_t>> Seen;
  for (const MedOp *Op : lastWrites(Func, Register, TRI).Ops)
    if (isRegisterValue(Op->Output, Register))
      Work.emplace_back(Op->Output, kHalfEightbyteBytes);
  while (!Work.empty()) {
    const auto [Value, At] = Work.back();
    Work.pop_back();
    if (Value.isConst() || At + kHalfEightbyteBytes > Value.Size ||
        !Seen.emplace(medValueKey(Value), At).second)
      continue;
    if (const PhiNode *Phi = Joins.lookup(medValueKey(Value))) {
      for (const auto &Argument : Phi->Args)
        Work.emplace_back(Argument.second, At);
      continue;
    }
    const MedOp *Op = Operations.lookup(medValueKey(Value));
    if (!Op || isMedCall(*Op))
      continue;
    const bool Unary = Op->NumInputs == 1;
    if (Unary && (Op->Opcode == NdOp::COPY || Op->Opcode == NdOp::INT_ZEXT)) {
      Work.emplace_back(Op->Inputs[0], At);
    } else if (Op->Opcode == NdOp::SUBBYTES && Op->NumInputs == 2 &&
               Op->Inputs[1].isConst()) {
      Work.emplace_back(Op->Inputs[0], At + Op->Inputs[1].ConstVal);
    } else if (Op->Opcode == NdOp::CONCAT && Op->NumInputs == 2) {
      // The second operand is the low part.
      const uint16_t Low = Op->Inputs[1].Size;
      if (At < Low) {
        Work.emplace_back(Op->Inputs[1], At);
        continue;
      }
      const MedOp *Upper = Operations.lookup(medValueKey(Op->Inputs[0]));
      const bool Kept = !Op->Inputs[0].isConst() && Upper &&
                        Upper->Opcode == NdOp::SUBBYTES &&
                        Upper->NumInputs == 2 && Upper->Inputs[1].isConst() &&
                        Upper->Inputs[1].ConstVal == Low &&
                        Upper->Inputs[0].Size == Op->Output.Size;
      if (!Kept)
        Work.emplace_back(Op->Inputs[0], At - Low);
    } else if (Op->Opcode == NdOp::INT_XOR && Op->NumInputs == 2 &&
               Op->Inputs[0] == Op->Inputs[1]) {
      continue;
    } else if (Op->Opcode != NdOp::LOAD || !Op->NumInputs ||
               !medStackPointerDerived(Op->Inputs[0], Frame)) {
      return true;
    }
  }
  return false;
}

FloatLeft FloatSources::leftOutside(const MedOp &Call) const {
  if (Call.NumInputs && Call.Inputs[0].isConst())
    if (const std::optional<bool> Floating =
            importReturnsFloat(Img, Call.Inputs[0].ConstVal))
      return *Floating ? FloatLeft::Result : FloatLeft::Nothing;
  return FloatLeft::Something;
}

FloatLeft FloatSources::leftBy(const MedOp &Call) {
  const FloatLeft Outside = leftOutside(Call);
  if (Outside == FloatLeft::Something && Call.Opcode == NdOp::CALL &&
      Call.NumInputs && Call.Inputs[0].isConst() &&
      Functions.count(Call.Inputs[0].ConstVal))
    return leftBy(Call.Inputs[0].ConstVal);
  return Outside;
}

const FloatSources::Body &FloatSources::bodyOf(va_t Entry) {
  const auto [It, New] = Bodies.try_emplace(Entry);
  Body &Left = It->second;
  if (!New)
    return Left;
  const MedFunc &Func = *Functions.at(Entry);
  if (Func.SourceTypeHint && Func.SourceTypeHint->ReturnType) {
    const NdTypeKind Kind = Func.SourceTypeHint->ReturnType->Kind;
    if (Kind == NdTypeKind::Float)
      Left.Own = FloatLeft::Result;
    else if (Kind != NdTypeKind::Int && Kind != NdTypeKind::Ptr &&
             Kind != NdTypeKind::Void)
      Left.Own = FloatLeft::Something;
    return Left;
  }
  const auto Note = [&](FloatLeft Kind) {
    Left.Own = std::max(Left.Own, Kind);
  };
  const LastWrites Vector = lastWrites(Func, TRI.FPReturnReg, TRI);
  const LastWrites Integer = lastWrites(Func, TRI.IntReturnReg, TRI);
  if (Vector.FromEntry)
    Note(FloatLeft::Something);
  llvm::SmallVector<const MedOp *, 4> Computed;
  for (const MedOp *Op : Vector.Ops) {
    if (!isMedCall(*Op)) {
      Computed.push_back(Op);
      continue;
    }
    // A call whose integer the return finds too is `return g(x);`, or the
    // last statement of a function that returns nothing.
    const bool Whole = llvm::is_contained(Integer.Ops, Op);
    const FloatLeft Outside = leftOutside(*Op);
    if (Outside == FloatLeft::Something && Op->Opcode == NdOp::CALL &&
        Op->NumInputs && Op->Inputs[0].isConst() &&
        Functions.count(Op->Inputs[0].ConstVal))
      Left.Calls.emplace_back(Op->Inputs[0].ConstVal, Whole);
    else
      Note(Whole ? Outside : std::min(Outside, FloatLeft::Something));
  }
  if (Computed.empty())
    return Left;
  MedByteDemand Demand(TRI, /*OtherRegistersRead=*/false);
  for (const MedBlock &Block : Func.Blocks) {
    for (const PhiNode &Phi : Block.Phis)
      Demand.define(Phi);
    for (const MedOp &Op : Block.Ops)
      Demand.define(Op);
  }
  Demand.settle();
  const MedValueMap<const MedOp *> Definitions = definitionsOf(Func);
  const InstructionReads Reads(instructionsOf(Entry), TRI.FPReturnReg);
  for (const MedOp *Op : Computed)
    Note(isRegisterValue(Op->Output, TRI.FPReturnReg) &&
                 !readElsewhere(Demand, Definitions, Reads, Op, TRI.FPReturnReg)
             ? FloatLeft::Result
             : FloatLeft::Something);
  return Left;
}

FloatLeft FloatSources::leftBy(va_t Entry) {
  if (const auto It = Known.find(Entry); It != Known.end())
    return It->second;
  // The functions the answer rests on, each left at the least its body alone
  // shows, then raised by those it ends with until nothing changes: a cycle
  // of calls leaves what enters it.
  std::unordered_map<va_t, FloatLeft> Left{{Entry, bodyOf(Entry).Own}};
  std::unordered_map<va_t, llvm::SmallVector<va_t, 2>> EndsWith;
  std::vector<va_t> Work{Entry};
  for (size_t I = 0; I < Work.size(); ++I)
    for (const auto &[Callee, Whole] : bodyOf(Work[I]).Calls)
      if (!Known.count(Callee)) {
        EndsWith[Callee].push_back(Work[I]);
        if (Left.emplace(Callee, bodyOf(Callee).Own).second)
          Work.push_back(Callee);
      }
  while (!Work.empty()) {
    const va_t At = Work.back();
    Work.pop_back();
    FloatLeft Now = bodyOf(At).Own;
    for (const auto &[Callee, Whole] : bodyOf(At).Calls) {
      const auto Settled = Known.find(Callee);
      const FloatLeft From =
          Settled != Known.end() ? Settled->second : Left.at(Callee);
      Now = std::max(Now, Whole ? From : std::min(From, FloatLeft::Something));
    }
    if (Now == Left.at(At))
      continue;
    Left[At] = Now;
    if (const auto Before = EndsWith.find(At); Before != EndsWith.end())
      Work.insert(Work.end(), Before->second.begin(), Before->second.end());
  }
  Known.insert(Left.begin(), Left.end());
  return Known.at(Entry);
}

} // namespace neverd
