//===- MedStackGuard.cpp - Values of a stack protector check --------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//

#include "neverd/ir/med/MedStackGuard.h"

#include "neverd/ir/TargetRegInfo.h"
#include "neverd/ir/low/ImportCallee.h"
#include "neverd/ir/med/MedStackAlignment.h"
#include "neverd/loader/BinaryImage.h"
#include "neverd/loader/SymbolDecoration.h"
#include "neverd/loader/X86LinuxPatchSites.h"

#include "llvm/ADT/DenseSet.h"
#include "llvm/ADT/STLExtras.h"

#include <optional>
#include <string>
#include <vector>

namespace neverd {

namespace {
/// Where a thread keeps its stack guard.
struct GuardSlot {
  NdMemoryAddressSpace Space;
  uint64_t Offset;
  uint16_t Bytes;
};

std::optional<GuardSlot> guardSlotOf(Arch Target) {
  switch (Target) {
  case Arch::X64:
    return GuardSlot{NdMemoryAddressSpace::X86FS, 0x28, 8};
  case Arch::X86:
    return GuardSlot{NdMemoryAddressSpace::X86GS, 0x14, 4};
  default:
    return std::nullopt;
  }
}

/// Whether \p Op makes of the values of \p Guard another of them: a copy, an
/// extension, a view, or the subtraction or exclusive OR of the check.
bool derives(const MedOp &Op, const MedValueMap<char> &Guard) {
  const auto Held = [&](const MedVar &Value) {
    return !Value.isConst() && Guard.count(medValueKey(Value)) != 0;
  };
  switch (Op.Opcode) {
  case NdOp::COPY:
  case NdOp::INT_ZEXT:
  case NdOp::INT_SEXT:
    return Op.NumInputs == 1 && Held(Op.Inputs[0]);
  case NdOp::SUBBYTES:
    return Op.NumInputs == 2 && Held(Op.Inputs[0]);
  case NdOp::INT_SUB:
  case NdOp::INT_XOR:
    return Op.NumInputs == 2 && (Held(Op.Inputs[0]) || Held(Op.Inputs[1]));
  default:
    return false;
  }
}

bool isValue(const MedVar &Value) { return Value.Size && !Value.isConst(); }

// A guard check tests the two words directly, or tests their difference
// (SUB or XOR) against zero. Keep the polarity and failure edge with the
// caller; peeling the zero test only identifies the two operands.
const MedOp *
guardOperands(const MedOp *Test,
              llvm::function_ref<const MedOp *(const MedVar &)> Source) {
  if (Test && Test->NumInputs == 2 &&
      (Test->Opcode == NdOp::INT_EQUAL || Test->Opcode == NdOp::INT_NOTEQUAL))
    for (unsigned I : {0u, 1u})
      if (Test->Inputs[I].isConst() && !Test->Inputs[I].ConstVal)
        if (const MedOp *Made = Source(Test->Inputs[1 - I]);
            Made && Made->NumInputs == 2 &&
            (Made->Opcode == NdOp::INT_SUB || Made->Opcode == NdOp::INT_XOR))
          return Made;
  return Test;
}
} // namespace

bool isThreadStackGuardWord(Arch Target, NdMemoryAddressSpace Space,
                            uint64_t Offset, uint16_t Bytes) {
  const auto Slot = guardSlotOf(Target);
  return Slot && Slot->Space == Space && Slot->Offset == Offset &&
         Slot->Bytes == Bytes;
}

MedStackGuard::MedStackGuard(const MedFunc &Func, Arch Target) {
  collectThreadGuard(Func, Target);
}

void MedStackGuard::collectThreadGuard(const MedFunc &Func, Arch Target) {
  const std::optional<GuardSlot> Slot = guardSlotOf(Target);
  if (!Slot)
    return;
  std::vector<const MedOp *> Loads;
  for (const MedBlock &Block : Func.Blocks)
    for (const MedOp &Op : Block.Ops)
      if (Op.Opcode == NdOp::LOAD && Op.MemoryAddressSpace == Slot->Space &&
          Op.NumInputs >= 1 && Op.Output.Size == Slot->Bytes)
        Loads.push_back(&Op);
  if (Loads.empty())
    return;
  MedValueMap<const MedOp *> Defs;
  for (const MedBlock &Block : Func.Blocks)
    for (const MedOp &Op : Block.Ops)
      if (isValue(Op.Output))
        Defs.try_emplace(medValueKey(Op.Output), &Op);
  // The address a load reads: a constant, or a copy of one.
  const auto AddressOf = [&](MedVar Value) -> std::optional<uint64_t> {
    // A chain of copies is no longer than the function has values.
    for (size_t Step = 0; Step <= Defs.size(); ++Step) {
      if (Value.isConst())
        return Value.ConstVal;
      const auto Def = Defs.find(medValueKey(Value));
      if (Def == Defs.end() || Def->second->Opcode != NdOp::COPY ||
          Def->second->NumInputs != 1)
        return std::nullopt;
      Value = Def->second->Inputs[0];
    }
    return std::nullopt;
  };
  MedValueMap<char> Seeds;
  for (const MedOp *Load : Loads)
    if (AddressOf(Load->Inputs[0]) == Slot->Offset)
      Seeds.try_emplace(medValueKey(Load->Output), 1);
  if (Seeds.empty())
    return;
  // A merge of guard values is one: the slot that holds the copy merges
  // wherever paths join.  Take every PHI for one, then drop each that
  // merges anything else, until none is left to drop.
  std::vector<const PhiNode *> Phis;
  for (const MedBlock &Block : Func.Blocks)
    for (const PhiNode &Phi : Block.Phis)
      if (isValue(Phi.Output) && !Phi.Args.empty())
        Phis.push_back(&Phi);
  for (;;) {
    MedValueMap<char> Now = Seeds;
    for (const PhiNode *Phi : Phis)
      Now.try_emplace(medValueKey(Phi->Output), 1);
    for (bool Changed = true; Changed;) {
      Changed = false;
      for (const MedBlock &Block : Func.Blocks)
        for (const MedOp &Op : Block.Ops)
          if (isValue(Op.Output) && derives(Op, Now))
            Changed |= Now.try_emplace(medValueKey(Op.Output), 1).second;
    }
    const size_t Before = Phis.size();
    llvm::erase_if(Phis, [&](const PhiNode *Phi) {
      return llvm::any_of(Phi->Args, [&](const auto &Arm) {
        return Arm.second.isConst() || !Now.count(medValueKey(Arm.second));
      });
    });
    if (Phis.size() == Before) {
      Values = std::move(Now);
      break;
    }
  }
  // A value nothing but the check reads belongs to it: the copy the frame
  // kept, loaded to be subtracted from or compared with the guard.
  MedValueMap<char> ReadElsewhere, ReadByCheck;
  const auto Held = [&](const MedVar &Value) {
    return !Value.isConst() && Values.count(medValueKey(Value)) != 0;
  };
  for (const MedBlock &Block : Func.Blocks) {
    for (const PhiNode &Phi : Block.Phis)
      for (const auto &Arm : Phi.Args)
        if (isValue(Arm.second))
          ReadElsewhere.try_emplace(medValueKey(Arm.second), 1);
    for (const MedOp &Op : Block.Ops) {
      const bool Compares =
          (Op.Opcode == NdOp::INT_EQUAL || Op.Opcode == NdOp::INT_NOTEQUAL) &&
          Op.NumInputs == 2 && (Held(Op.Inputs[0]) || Held(Op.Inputs[1]));
      const bool Check =
          Compares ||
          (isValue(Op.Output) && Held(Op.Output) &&
           (Op.Opcode == NdOp::INT_SUB || Op.Opcode == NdOp::INT_XOR));
      for (uint8_t I = 0; I < Op.NumInputs; ++I)
        if (isValue(Op.Inputs[I]))
          (Check ? ReadByCheck : ReadElsewhere)
              .try_emplace(medValueKey(Op.Inputs[I]), 1);
    }
  }
  for (const auto &[Key, Read] : ReadByCheck) {
    (void)Read;
    if (!ReadElsewhere.count(Key))
      Values.try_emplace(Key, 1);
  }
}

MedStackGuard::MedStackGuard(const MedFunc &Func, const BinaryImage &Image) {
  // The kernel and userspace assign different meanings to FS and GS.
  if (!Image.X86LinuxSites)
    collectThreadGuard(Func, Image.Arch);
  const auto *Kernel = Image.X86LinuxSites && Image.X86LinuxSites->Protector
                           ? &*Image.X86LinuxSites->Protector
                           : nullptr;
  if ((!Kernel &&
       (Image.Arch != Arch::ARM || Image.ImportStubIndices.empty())) ||
      !Image.isELF() || Image.IsRelocatable || Func.Blocks.empty())
    return;

  // A compiler-generated comparison branches to a terminal failure call
  // on mismatch. An arbitrary comparison of a global with a local is not
  // evidence that the return register holds no result.
  llvm::SmallDenseSet<int, 2> Failures;
  for (const auto &Block : Func.Blocks) {
    if (!Block.Succs.empty() || !Block.ExceptionalSuccs.empty() ||
        Block.Ops.empty())
      continue;
    const auto &Op = Block.Ops.back();
    if (Op.Opcode != NdOp::CALL || !Op.NumInputs || !Op.Inputs[0].isConst())
      continue;
    const auto Target = Op.Inputs[0].ConstVal;
    const auto *Import = Kernel ? nullptr : Image.findImportStubAt(Target);
    if ((Kernel ? Target == Kernel->Failure
                : Import && Import->Name == "__stack_chk_fail") &&
        !Image.functionHasBytePatch(Target))
      Failures.insert(Block.Id);
  }
  if (Failures.empty())
    return;

  // The integer comparison alone says nothing about a result in the
  // floating-point bank or one recovered as a register pair.
  const auto &TRI = getTargetRegInfo(Image.Arch);
  const auto Word = TRI.integerReturnWordBytes();
  if (!Func.MultiReturn.empty() ||
      (Func.ReturnType && (Func.ReturnType->Kind != NdTypeKind::Int ||
                           Func.ReturnType->Size > Word)))
    return;
  MedValueMap<const MedOp *> Defs;
  for (const auto &Block : Func.Blocks)
    for (const auto &Op : Block.Ops) {
      if (Op.Output.Kind == MedVar::Reg && Op.Output.RegOff == TRI.FPReturnReg)
        return;
      if (isValue(Op.Output))
        Defs.try_emplace(medValueKey(Op.Output), &Op);
    }
  const auto Def = [&](const MedVar &V) -> const MedOp * {
    if (!isValue(V))
      return nullptr;
    const auto It = Defs.find(medValueKey(V));
    return It == Defs.end() ? nullptr : It->second;
  };
  const auto WordLoad = [&](const MedVar &V) -> const MedOp * {
    const auto *Op = Def(V);
    return Op && Op->Opcode == NdOp::LOAD && Op->NumInputs == 1 &&
                   Op->MemoryAddressSpace == NdMemoryAddressSpace::Default &&
                   Op->Output.Size == Word
               ? Op
               : nullptr;
  };
  const auto Constant = [&](const MedVar &V) -> std::optional<uint32_t> {
    if (V.isConst())
      return uint32_t(V.ConstVal);
    const auto *Op = Def(V);
    if (Op && Op->Opcode == NdOp::COPY && Op->NumInputs == 1 &&
        Op->Inputs[0].isConst())
      return uint32_t(Op->Inputs[0].ConstVal);
    return std::nullopt;
  };
  // Linked Thumb code addresses the import slot with PC plus a signed
  // literal. Only the relative offset can be read from the image. The GOT
  // binding supplies identity, never the run-time value of either load.
  const auto SlotOf = [&](const MedVar &V) -> std::optional<uint32_t> {
    if (auto Slot = Constant(V))
      return Slot;
    const auto *Add = Def(V);
    if (!Add || Add->Opcode != NdOp::INT_ADD || Add->NumInputs != 2 ||
        Add->Output.Size != Word || !Add->Inputs[1].isConst())
      return std::nullopt;
    const auto *Load = WordLoad(Add->Inputs[0]);
    if (!Load)
      return std::nullopt;
    const auto Literal = Constant(Load->Inputs[0]);
    if (!Literal)
      return std::nullopt;
    const auto Offset = Image.readImmutableARMLiteral(*Literal, Word);
    if (!Offset)
      return std::nullopt;
    return uint32_t(*Offset + Add->Inputs[1].ConstVal);
  };
  const auto Guard = [&](const MedVar &V) {
    if (Kernel) {
      const auto *Read = Def(V);
      const auto Space = Image.Arch == Arch::X64 ? NdMemoryAddressSpace::X86GS
                                                 : NdMemoryAddressSpace::X86FS;
      return Read && Read->Opcode == NdOp::LOAD && Read->NumInputs == 1 &&
             Read->MemoryAddressSpace == Space && Read->Output.Size == Word &&
             Read->Inputs[0].isConst() &&
             Read->Inputs[0].ConstVal == Kernel->Guard;
    }
    const auto *Load = WordLoad(V);
    const auto *Pointer = Load ? WordLoad(Load->Inputs[0]) : nullptr;
    if (!Pointer)
      return false;
    const auto Slot = SlotOf(Pointer->Inputs[0]);
    if (!Slot)
      return false;
    const auto Bindings = Image.collectImportStorageSlot(*Slot);
    const auto It = Bindings.Slots.find(*Slot);
    return It != Bindings.Slots.end() && It->second.Addend == 0 &&
           It->second.Name == "__stack_chk_guard";
  };

  EntryStackOffsetProof Frame(Func, Image.Arch, Image.abiFormat(),
                              Func.EntryKind);
  const MedVar *Saved = nullptr;
  for (const auto &Op : Func.Blocks.front().Ops)
    if (Op.Opcode == NdOp::STORE && Op.NumInputs == 2 &&
        Op.MemoryAddressSpace == NdMemoryAddressSpace::Default &&
        Guard(Op.Inputs[1])) {
      Saved = &Op.Inputs[0];
      break;
    }
  const auto &Inherited = Func.InheritedGuard;
  if (!Saved && (!Kernel || !Inherited))
    return;
  const auto SameSlot = [&](const MedVar &Address) {
    if (Saved)
      return Frame.samePrivateSlot(*Saved, Address, Word);
    if (!Inherited->FramePointer)
      return Frame.offset(Address) == Inherited->Offset;
    // i386 addresses are extended after the native-width EBP addition.
    const auto *Add = Def(Address);
    if (Word == 4 && Add && Add->Opcode == NdOp::INT_ZEXT &&
        Add->NumInputs == 1)
      Add = Def(Add->Inputs[0]);
    if (!Add || Add->Opcode != NdOp::INT_ADD || Add->NumInputs != 2 ||
        Add->Output.Size != Word || !Add->Inputs[1].isConst() ||
        Add->Inputs[1].Size != Word)
      return false;
    const auto &Base = Add->Inputs[0];
    const auto Displacement = Add->Inputs[1].ConstVal;
    const int64_t Offset =
        Word == 4 ? int32_t(Displacement) : int64_t(Displacement);
    return Offset == Inherited->Offset && Base.Kind == MedVar::Reg &&
           !Base.SSAVer && Base.Size == Word && TRI.isFramePointer(Base.RegOff);
  };
  for (const auto &Block : Func.Blocks) {
    if (Block.Succs.size() != 2 || Block.Ops.empty())
      continue;
    const auto &Branch = Block.Ops.back();
    if (Branch.Opcode != NdOp::COND_BR || Branch.NumInputs != 2 ||
        !Branch.Inputs[0].isConst())
      continue;
    // The compiler can jump to the successful epilogue and leave the
    // mismatch as fallthrough. Successor order does not encode polarity.
    const int A = Block.Succs[0], B = Block.Succs[1];
    const bool FailsA = Failures.contains(A);
    if (FailsA == Failures.contains(B))
      continue;
    const auto Target = Branch.Inputs[0].ConstVal;
    const bool TakesA = Func.Blocks[A].StartAddr == Target;
    if (TakesA == (Func.Blocks[B].StartAddr == Target))
      continue;
    const bool JumpsToFailure = TakesA == FailsA;
    const auto *Compare = Def(Branch.Inputs[1]);
    if (!Compare || Compare->NumInputs != 2 ||
        (JumpsToFailure ? Compare->Opcode != NdOp::INT_NOTEQUAL
                        : !Kernel || Compare->Opcode != NdOp::INT_EQUAL))
      continue;
    if (Kernel)
      Compare = guardOperands(Compare, Def);
    for (unsigned I : {0u, 1u}) {
      const auto *Reload = WordLoad(Compare->Inputs[1 - I]);
      if (!Reload || !Guard(Compare->Inputs[I]) || !SameSlot(Reload->Inputs[0]))
        continue;
      // x86 exposes both outputs of the check: the flag test and the
      // accumulator difference. Match the exact two SSA inputs. A later
      // write to EAX on the success edge is not part of the check.
      if (Kernel)
        for (const auto &Op : Block.Ops)
          if ((Op.Opcode == NdOp::INT_SUB || Op.Opcode == NdOp::INT_XOR) &&
              Op.NumInputs == 2 && Op.Output.Size == Word &&
              Op.Inputs[0] == Compare->Inputs[1 - I] &&
              Op.Inputs[1] == Compare->Inputs[I])
            Values.try_emplace(medValueKey(Op.Output), 1);
      for (const auto &Input : {Compare->Inputs[0], Compare->Inputs[1]})
        Values.try_emplace(medValueKey(Input), 1);
      for (const auto &Op : Block.Ops)
        if (Op.Opcode == NdOp::COPY && Op.NumInputs == 1 &&
            (Op.Inputs[0] == Compare->Inputs[0] ||
             Op.Inputs[0] == Compare->Inputs[1]) &&
            isValue(Op.Output))
          Values.try_emplace(medValueKey(Op.Output), 1);
      break;
    }
  }
}

/// Whether \p Call goes to the C library's report of a smashed stack.
static bool reportsSmashedStack(const MedCallInfo &Call,
                                const BinaryImage &Image) {
  const va_t Target = Call.TargetAddr;
  if (!Target || Image.functionHasBytePatch(Target))
    return false;
  std::string Name = importCalleeCName(Image, Target);
  if (Name.empty())
    Name = cNameOfSymbol(Image.statedFunctionNameAt(Target), Image.Format,
                         Image.Arch)
               .str();
  // i386 calls a copy of its own past the PLT, and OpenBSD names another.
  return Name == "__stack_chk_fail" || Name == "__stack_chk_fail_local" ||
         Name == "__stack_smash_handler";
}

std::set<int64_t> stackGuardWords(
    const MedFunc &Func, const BinaryImage &Image,
    llvm::function_ref<std::optional<int64_t>(const MedVar &)> PlaceOf) {
  std::set<int64_t> Words;
  const auto Guard =
      Image.X86LinuxSites ? MedStackGuard{} : MedStackGuard(Func, Image.Arch);
  std::vector<int> Reports;
  for (const MedCallInfo &Call : Func.CallInfos)
    if (reportsSmashedStack(Call, Image))
      Reports.push_back(Call.BlockId);
  if (Reports.empty() && Guard.empty())
    return Words;

  MedValueMap<const MedOp *> Definitions;
  for (const MedBlock &Block : Func.Blocks)
    for (const MedOp &Op : Block.Ops)
      if (isValue(Op.Output))
        Definitions.try_emplace(medValueKey(Op.Output), &Op);
  // The operation that makes a value, past the copies of it.
  const auto Source = [&](MedVar Value) -> const MedOp * {
    for (size_t Step = 0; Step <= Definitions.size(); ++Step) {
      const auto Found = Value.isConst() ? Definitions.end()
                                         : Definitions.find(medValueKey(Value));
      if (Found == Definitions.end())
        return nullptr;
      if (Found->second->Opcode != NdOp::COPY)
        return Found->second;
      Value = Found->second->Inputs[0];
    }
    return nullptr;
  };
  // The word of the frame a value was loaded from.
  const auto WordOf = [&](const MedVar &Value) -> std::optional<int64_t> {
    const MedOp *Load = Source(Value);
    if (!Load || Load->Opcode != NdOp::LOAD)
      return std::nullopt;
    return PlaceOf(Load->Inputs[0]);
  };

  for (const MedBlock &Block : Func.Blocks) {
    if (Block.Ops.empty() || Block.Ops.back().Opcode != NdOp::COND_BR ||
        Block.Ops.back().NumInputs < 2 ||
        llvm::none_of(
            Block.Succs,
            [&](int Next) { return llvm::is_contained(Reports, Next); }))
      continue;
    const MedOp *Test = Source(Block.Ops.back().Inputs[1]);
    while (Test && Test->Opcode == NdOp::BOOL_NOT)
      Test = Source(Test->Inputs[0]);
    Test = guardOperands(Test, Source);
    if (!Test || Test->NumInputs != 2)
      continue;
    switch (Test->Opcode) {
    case NdOp::INT_EQUAL:
    case NdOp::INT_NOTEQUAL:
    case NdOp::INT_SUB:
    case NdOp::INT_XOR:
      break;
    default:
      continue;
    }
    // The other side is the guard itself, which no frame keeps.
    const auto Left = WordOf(Test->Inputs[0]), Right = WordOf(Test->Inputs[1]);
    if (Left.has_value() != Right.has_value())
      Words.insert(Left ? *Left : *Right);
  }
  if (Guard.empty())
    return Words;

  // An image without names still shows a guard that lies in the thread.
  bool Leaves = false;
  std::set<int64_t> Taken, Compared;
  for (const MedBlock &Block : Func.Blocks)
    for (const MedOp &Op : Block.Ops)
      switch (Op.Opcode) {
      case NdOp::RETURN:
        Leaves = true;
        break;
      case NdOp::BRANCH:
      case NdOp::INDIR_BR:
        Leaves |= Block.Succs.empty();
        break;
      case NdOp::CALL:
      case NdOp::INDIR_CALL:
        Leaves |= Op.IsTailCall;
        break;
      case NdOp::STORE:
        if (!Op.Dead && Op.NumInputs == 2 && Guard.holds(Op.Inputs[1]))
          if (const auto Place = PlaceOf(Op.Inputs[0]))
            Taken.insert(*Place);
        break;
      case NdOp::INT_EQUAL:
      case NdOp::INT_NOTEQUAL:
      case NdOp::INT_SUB:
      case NdOp::INT_XOR:
        for (unsigned I : {0u, 1u})
          if (Op.NumInputs == 2 && Guard.holds(Op.Inputs[1 - I]))
            if (const auto Word = WordOf(Op.Inputs[I]))
              Compared.insert(*Word);
        break;
      default:
        break;
      }
  for (const int64_t Word : Taken)
    if (!Leaves || Compared.count(Word))
      Words.insert(Word);
  return Words;
}

} // namespace neverd
