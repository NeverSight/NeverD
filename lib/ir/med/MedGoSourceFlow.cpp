//===- MedGoSourceFlow.cpp - Go defer, panic and recover as C -------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//

#include "neverd/ir/med/MedGoSourceFlow.h"

#include "abi/MedABIPassDetail.h"
#include "pass/MedEntryStackOffsets.h"

#include "neverd/ir/Limits.h"
#include "neverd/ir/TargetRegInfo.h"
#include "neverd/ir/low/GoCallContract.h"
#include "neverd/ir/med/IndirectCallSlot.h"
#include "neverd/ir/med/MedCallingConvDetail.h"
#include "neverd/ir/med/MedGoResults.h"
#include "neverd/lift/AArch64/AArch64Regs.h"
#include "neverd/lift/X86/X86Regs.h"
#include "neverd/loader/BinaryImage.h"
#include "neverd/loader/SymbolDecoration.h"

#include "llvm/ADT/STLExtras.h"
#include "llvm/ADT/StringExtras.h"

#include <algorithm>
#include <bitset>
#include <map>
#include <set>
#include <tuple>

using namespace neverd;

namespace {

std::string hex(va_t Address) { return "0x" + llvm::utohexstr(Address); }

/// The C name of the image's symbol for the target of \p Op, a direct call,
/// or empty: Mach-O's symbols carry an underscore the runtime's names do not.
std::string calleeSymbol(const BinaryImage &Img, const MedOp &Op) {
  if (Op.Opcode != NdOp::CALL || Op.NumInputs < 1 || !Op.Inputs[0].isConst())
    return std::string();
  const Symbol *Named = Img.findSymbolAt(Op.Inputs[0].ConstVal);
  return Named ? cNameOfSymbol(Named->Name, Img.Format, Img.Arch).str()
               : std::string();
}

/// What \p Path, a deferreturn path the normal path ends in too, reads of the
/// body's values, each as an offset from the entry stack pointer, through
/// copies and constant additions; none when it reads anything else.
std::optional<std::vector<std::pair<MedVar, int64_t>>>
stackPointerSeeds(const MedFunc &Func, const MedBlock &Path, Arch A) {
  // A variable as MedVar compares it.
  using Key = std::tuple<int, int, int>;
  const auto KeyOf = [](const MedVar &V) {
    return Key{static_cast<int>(V.Kind), V.Id, V.SSAVer};
  };
  std::map<Key, const MedOp *> Defs;
  for (const MedBlock &Block : Func.Blocks)
    for (const MedOp &Op : Block.Ops)
      if (Op.Output.Id >= 0 && !Op.Output.isConst())
        Defs.emplace(KeyOf(Op.Output), &Op);
  const uint64_t StackPointer = getTargetRegInfo(A).StackPointer;
  // \p V as an offset from the entry stack pointer.
  const auto Offset = [&](MedVar V) -> std::optional<int64_t> {
    int64_t Sum = 0;
    for (unsigned Steps = 0; Steps < 32; ++Steps) {
      if (V.Kind == MedVar::Reg && V.RegOff == StackPointer && V.SSAVer == 0)
        return Sum;
      const auto Def = Defs.find(KeyOf(V));
      if (Def == Defs.end() || Def->second->NumInputs < 1)
        return std::nullopt;
      const MedOp &Op = *Def->second;
      if (Op.Opcode == NdOp::COPY && Op.NumInputs == 1) {
        V = Op.Inputs[0];
        continue;
      }
      // A constant narrower than the sum adds the same however it widens
      // only with its sign bit clear.
      const MedVar &Constant = Op.Inputs[Op.NumInputs > 1 ? 1 : 0];
      const bool Exact = Constant.Size == Op.Output.Size ||
                         (Constant.Size && Constant.Size < Op.Output.Size &&
                          Constant.Size < 8 &&
                          (Constant.ConstVal >> (Constant.Size * 8 - 1)) == 0);
      if ((Op.Opcode == NdOp::INT_ADD || Op.Opcode == NdOp::INT_SUB) &&
          Op.NumInputs == 2 && Op.Inputs[1].isConst() && Exact) {
        const auto Constant = static_cast<int64_t>(Op.Inputs[1].ConstVal);
        Sum += Op.Opcode == NdOp::INT_ADD ? Constant : -Constant;
        V = Op.Inputs[0];
        continue;
      }
      return std::nullopt;
    }
    return std::nullopt;
  };
  // MedSSA can seed the ABI's former register result at a disconnected
  // recovery entry. Once returnGoStackResults has replaced the return with
  // a frame load, a seed with no users needs no value from the body.
  const auto UnusedResultSeed = [&](const MedOp &Seed) {
    if (!Func.StackArgumentsOnly || Func.GoStackResults.empty() ||
        Seed.Addr != Path.StartAddr || Seed.NumInputs != 1 ||
        !med_calling_conv_detail::isRenamedEntryLiveInCopy(
            Seed, getTargetRegInfo(A).IntReturnReg))
      return false;
    const auto Result = KeyOf(Seed.Output);
    for (const auto &Block : Func.Blocks) {
      for (const auto &Phi : Block.Phis)
        for (const auto &Arg : Phi.Args)
          if (KeyOf(Arg.second) == Result)
            return false;
      for (const auto &User : Block.Ops)
        for (unsigned I = 0; I < User.NumInputs; ++I)
          if (KeyOf(User.Inputs[I]) == Result)
            return false;
    }
    return true;
  };
  // A join where the path begins is no read: one an operation reads has no
  // offset below (readsJoinAt refuses it first).
  std::vector<std::pair<MedVar, int64_t>> Seeds;
  std::set<Key> Defined, Seeded;
  for (const MedOp &Op : Path.Ops) {
    if (UnusedResultSeed(Op))
      continue;
    for (unsigned I = 0; I < Op.NumInputs; ++I) {
      const MedVar &Input = Op.Inputs[I];
      if (Input.isConst() || Input.Id < 0 || Defined.count(KeyOf(Input)) ||
          Seeded.count(KeyOf(Input)))
        continue;
      // The intrinsic's constant first operand names it, not a value.
      if (Op.Opcode == NdOp::INTRINSIC && I == 0)
        continue;
      // Include the entry stack pointer itself. A stack result can use
      // the copy in the body's local slot, which a recovery bypasses.
      const auto At = Offset(Input);
      if (!At)
        return std::nullopt;
      Seeded.insert(KeyOf(Input));
      Seeds.emplace_back(Input, *At);
    }
    if (Op.Output.Id >= 0 && !Op.Output.isConst())
      Defined.insert(KeyOf(Op.Output));
  }
  return Seeds;
}

/// Whether \p Func reads the data word of a value recover() returns: Go
/// returns an interface value in two registers, RAX and RBX on x86-64 and X0
/// and X1 on arm64, and the call of gorecover leaves the data word in the
/// second, which C's result does not carry.
bool recoverDataWordRead(const MedFunc &Func, const BinaryImage &Img) {
  const uint64_t DataWord =
      Img.Arch == Arch::AArch64 ? a64reg::X1 : x86reg::RBX;
  std::set<int> Sites;
  for (const MedBlock &Block : Func.Blocks)
    for (const MedOp &Op : Block.Ops)
      if (goSupportCallFor(calleeSymbol(Img, Op)) == GoSupportCall::Recover)
        Sites.insert(Op.CallSiteId);
  if (Sites.empty())
    return false;
  std::set<std::pair<int, int>> Words;
  for (const MedCallClobber &Clobber : Func.CallClobbers)
    if (Sites.count(Clobber.CallSiteId) && Clobber.Value.Kind == MedVar::Reg &&
        Clobber.Value.RegOff == DataWord)
      Words.emplace(Clobber.Value.Id, Clobber.Value.SSAVer);
  // A join of the word passes it on, and is no read: arm64's MedIR joins
  // every register where paths meet, used or not.
  const auto Carries = [&](const MedVar &V) {
    return V.Kind == MedVar::Reg && Words.count({V.Id, V.SSAVer});
  };
  for (bool Changed = true; Changed;) {
    Changed = false;
    for (const MedBlock &Block : Func.Blocks)
      for (const PhiNode &Phi : Block.Phis)
        if (Phi.Output.Kind == MedVar::Reg && !Carries(Phi.Output) &&
            llvm::any_of(Phi.Args, [&](const auto &Arg) {
              return Carries(Arg.second);
            })) {
          Words.emplace(Phi.Output.Id, Phi.Output.SSAVer);
          Changed = true;
        }
  }
  for (const MedBlock &Block : Func.Blocks)
    for (const MedOp &Op : Block.Ops)
      for (unsigned I = 0; I < Op.NumInputs; ++I)
        if (Carries(Op.Inputs[I]))
          return true;
  return false;
}

/// Whether \p Func reads a value joined where \p Block begins: in an
/// operation, a call's arguments or a returned record's fields, or through a
/// join, or a register a call preserves, whose own value it reads. MedIR joins
/// a register where paths meet whether anything reads it or not (arm64's
/// every register), as the scratch registers two calls leave apart before a
/// deferreturn path both reach.
bool readsJoinAt(const MedFunc &Func, const MedBlock &Block) {
  if (Block.Phis.empty())
    return false;
  using Key = std::tuple<int, int, int>;
  const auto KeyOf = [](const MedVar &V) {
    return Key{static_cast<int>(V.Kind), V.Id, V.SSAVer};
  };
  std::set<Key> Read;
  const auto Note = [&](const MedVar &V) {
    return !V.isConst() && Read.insert(KeyOf(V)).second;
  };
  for (const MedBlock &Each : Func.Blocks)
    for (const MedOp &Op : Each.Ops)
      for (unsigned I = 0; I < Op.NumInputs; ++I)
        Note(Op.Inputs[I]);
  for (const MedCallInfo &Call : Func.CallInfos)
    for (const MedVar &Argument : Call.Args)
      Note(Argument);
  for (const MedStructReturnCandidate &Candidate : Func.StructReturnCandidates)
    for (const MedVar &Field : Candidate.Fields)
      Note(Field);
  for (bool Changed = true; Changed;) {
    Changed = false;
    for (const MedBlock &Each : Func.Blocks)
      for (const PhiNode &Phi : Each.Phis)
        if (Read.count(KeyOf(Phi.Output)))
          for (const auto &Arg : Phi.Args)
            Changed |= Note(Arg.second);
    for (const MedCallClobber &Clobber : Func.CallClobbers)
      if (Read.count(KeyOf(Clobber.Value)))
        Changed |= Note(Clobber.PreservedInput);
  }
  return llvm::any_of(Block.Phis, [&](const PhiNode &Phi) {
    return Read.count(KeyOf(Phi.Output)) != 0;
  });
}

// runtime.deferconvert takes one _defer pointer (runtime/panic.go).
// Go 1.22 returns the new head. Go 1.23 updates the list in place.
// Let the program's own helper handle both the list and its result.
// It needs no translated activation.
bool passesDeferRecord(const BinaryImage &Img, const MedFunc &Func,
                       const MedBlock &Block, int Index) {
  const MedOp &Op = Block.Ops[Index];
  const va_t Target = Op.Inputs[0].ConstVal;
  const unsigned Word = getTargetRegInfo(Img.Arch).PointerSize;
  if (!usesGoRegisterArguments(Img, Target) ||
      goFrameArgumentBytes(Img, Target) != Word ||
      goRegisterArgumentBound(Img, Target) != 1 ||
      Op.RegisterContract != callRegisterContractOf(Img, Func.Entry, Target))
    return false;
  const MedCallInfo *CI = Func.findCall(Block.Id, Index);
  return CI && !CI->IsIndirect && CI->TargetAddr == Target &&
         CI->ArgumentsInCalleeRegisterOrder &&
         CI->IntegerRegisterArgCount == 1 &&
         CI->FloatingRegisterArgCount == 0 &&
         goSupportCallPasses(GoSupportCall::DeferConvert, CI->Args.size()) &&
         CI->Args.front().Size == Word;
}

// A name alone cannot establish the split between the arguments and the
// results in a Go stack frame. Check the recorded frame and the value the
// call actually defines. Each C view also checks its final argument count.
std::string stackRoutineProblem(const BinaryImage &Img, const MedOp &Op,
                                const std::string &Name, GoSupportCall Kind) {
  const auto Target = Op.Inputs[0].ConstVal;
  const unsigned Word = getTargetRegInfo(Img.Arch).PointerSize;
  if (goKeepsRuntimeCall(Kind, /*StackArguments=*/true)) {
    // Only a storing barrier binds the destination and value before SSA.
    // A buffer barrier provides no such pair, even in a mixed image.
    const auto Expected = goWriteBarrierArguments(Img, Target);
    if (!isGoWriteBarrierContract(Op.RegisterContract) || !Expected ||
        !Op.IntegerCallSignature || *Op.IntegerCallSignature != *Expected ||
        Op.NumInputs != 1 + Expected->Parameters.size() ||
        !goSupportCallPasses(Kind, Op.NumInputs - 1, /*StackArguments=*/true) ||
        Op.Inputs[1].Size != Word || Op.Inputs[2].Size != Word)
      return "its call of " + Name + " has no proven storing barrier arguments";
    return {};
  }
  const auto Layout = goStackRoutine(Kind);
  if (!Layout ||
      (Kind == GoSupportCall::Malloc && Name != "runtime.mallocgc") ||
      (Kind == GoSupportCall::Throw && Name != "runtime.throw"))
    return "its call of " + Name + " has no stack-ABI routine";
  if (!goTakesStackArguments(Img, Target) ||
      goFrameArgumentBytes(Img, Target) !=
          (Layout->Arguments + Layout->Results + Layout->DummyWords) * Word)
    return "its call of " + Name + " has no matching stack frame";
  if (Layout->Results && Op.Output.Size != Layout->Results * Word)
    return "its call of " + Name + " does not return all its stack words";
  return {};
}

// The legacy record gives the copy layout, not the callable. Follow a
// saved funcval through full-word copies only. A scalar with the same bits
// must never become a code pointer.
std::optional<va_t> savedClosure(MedDefinitionIndex &Defs, MedVar V,
                                 unsigned Word) {
  for (unsigned I = 0; I < limits::ir::kGoDeferValueSteps; ++I) {
    if (V.isConst() && !V.ConstVal)
      return 0;
    if (V.Size != Word)
      return std::nullopt;
    if (V.isConst()) {
      if (V.Provenance != ConstantAddressProvenance::Address &&
          V.Provenance != ConstantAddressProvenance::DataAddress)
        return std::nullopt;
      return V.ConstVal;
    }
    const MedOp *Op = Defs.find(V);
    if (!Op || Op->Opcode != NdOp::COPY || Op->NumInputs != 1)
      return std::nullopt;
    V = Op->Inputs[0];
  }
  return std::nullopt;
}

// Only the low byte reaches the defer mask. The compiler can clear a bit
// in a wider register before storing its low byte. Keep both bounds so a
// known out-of-range bit is an error even with an unknown incoming mask.
struct DeferMask {
  uint8_t Required = 0;
  uint8_t Possible = UINT8_MAX;
};

DeferMask savedMask(MedDefinitionIndex &Defs, const MedVar &Value,
                    unsigned Remaining = limits::ir::kGoDeferValueSteps) {
  if (!Value.Size || !Remaining)
    return {};
  if (Value.isConst()) {
    const auto Byte = static_cast<uint8_t>(Value.ConstVal);
    return {Byte, Byte};
  }
  const auto *Op = Defs.find(Value);
  if (!Op)
    return {};
  if ((Op->NumInputs == 1 &&
       (Op->Opcode == NdOp::COPY || Op->Opcode == NdOp::INT_ZEXT ||
        Op->Opcode == NdOp::INT_SEXT)) ||
      (Op->Opcode == NdOp::SUBBYTES && Op->NumInputs == 2 &&
       Op->Inputs[1].isConst() && Op->Inputs[1].ConstVal == 0))
    return savedMask(Defs, Op->Inputs[0], Remaining - 1);
  if (Op->NumInputs != 2 ||
      (Op->Opcode != NdOp::INT_AND && Op->Opcode != NdOp::INT_OR))
    return {};
  const unsigned C = Op->Inputs[1].isConst() ? 1 : 0;
  if (!Op->Inputs[C].isConst())
    return {};
  auto Bits = savedMask(Defs, Op->Inputs[1 - C], Remaining - 1);
  const auto Byte = static_cast<uint8_t>(Op->Inputs[C].ConstVal);
  if (Op->Opcode == NdOp::INT_AND) {
    Bits.Required &= Byte;
    Bits.Possible &= Byte;
  } else {
    Bits.Required |= Byte;
    Bits.Possible |= Byte;
  }
  return Bits;
}

// Each visible bit promises a complete call. Record the words written on
// every path to a mask update. A bypass edge cannot borrow a store from
// the other arm, and a loop cannot initialize its own first iteration.
std::string checkSavedWords(const MedFunc &Func, const GoSourceFlow &Flow,
                            MedEntryStackOffsets &Offsets,
                            MedDefinitionIndex &Defs, unsigned Word) {
  // Bit zero tracks the mask itself. Each call adds its closure and at
  // most MaxWords saved arguments. Shared sources need only one bit.
  constexpr unsigned Registered =
      1 + GoOpenCodedDeferInfo::MaxSlots * (1 + GoSavedCall::MaxWords);
  using Written = std::bitset<Registered + GoOpenCodedDeferInfo::MaxSlots>;
  std::map<int64_t, unsigned> Fields;
  std::map<int64_t, unsigned> ClosureBits;
  std::vector<Written> Needed;
  for (auto [I, Call] : llvm::enumerate(Flow.SavedCalls)) {
    auto &Required = Needed.emplace_back();
    const auto Require = [&](int64_t At) {
      const auto It = Fields.emplace(At, Fields.size() + 1).first;
      Required.set(It->second);
    };
    Require(Flow.OpenSlotList[I]);
    ClosureBits.emplace(Flow.OpenSlotList[I], Registered + I);
    for (const auto At : Call.Arguments)
      Require(At);
  }
  const auto Mask = *Flow.OpenBits;
  std::map<int, const MedBlock *> Blocks;
  for (const auto &Block : Func.Blocks)
    Blocks.emplace(Block.Id, &Block);
  std::map<int, Written> Incoming;
  std::vector<std::pair<const MedBlock *, Written>> Work{
      {&Func.Blocks.front(), {}}};
  while (!Work.empty()) {
    auto [Block, Have] = Work.back();
    Work.pop_back();
    const auto [It, First] = Incoming.emplace(Block->Id, Have);
    if (!First) {
      Have &= It->second;
      if (It->second == Have)
        continue;
      It->second = Have;
    }
    for (const MedOp &Op : Block->Ops) {
      if ((Op.Opcode == NdOp::CALL || Op.Opcode == NdOp::INDIR_CALL) &&
          !Have.test(0))
        return "a call can unwind before its defer mask is initialized";
      if (Op.Opcode != NdOp::STORE || Op.NumInputs < 2)
        continue;
      const auto At = Offsets.query(Op.Inputs[0]);
      if (!At)
        continue;
      const auto &Value = Op.Inputs[1];
      if (*At <= Mask && *At > Mask - Value.Size) {
        const auto Bits = savedMask(Defs, Value);
        if (*At != Mask || Value.Size != 1 || Bits.Required >> Needed.size())
          return "a defer mask update has no proven set of slots";
        // A conditional defer can leave zeroed words on the inactive arm.
        // Every possibly active bit needs initialized storage. A bit
        // known to be set also needs a registration on every arm. For a
        // dynamic bit the activation tests the actual closure before
        // reading the arguments and rejects an unbound bit or a mismatch.
        for (auto [Bit, Required] : llvm::enumerate(Needed))
          if (((Bits.Possible & (1u << Bit)) &&
               (Required & Have) != Required) ||
              ((Bits.Required & (1u << Bit)) && !Have.test(Registered + Bit)))
            return "a defer bit can be set before its call is saved";
        Have.set(0);
        continue;
      }
      for (const auto &[Offset, Index] : Fields) {
        if (*At <= Offset - Value.Size || *At >= Offset + Word)
          continue;
        // The prologue can zero a pair of pointer slots with one store.
        Have.set(Index, *At <= Offset && *At >= Offset + Word - Value.Size);
        if (const auto Closure = ClosureBits.find(Offset);
            Closure != ClosureBits.end())
          Have.set(Closure->second,
                   *At == Offset && Value.Size == Word &&
                       savedClosure(Defs, Value, Word).value_or(0) != 0);
      }
    }
    for (int ID : Block->Succs) {
      const auto Succ = Blocks.find(ID);
      if (Succ == Blocks.end())
        return "a defer path has no successor block";
      Work.emplace_back(Succ->second, Have);
    }
  }
  return {};
}

// Recover only complete word arguments. Gaps can be padding, or results
// that the deferred call writes. Neither can be treated as an argument.
std::string bindStackDefers(const BinaryImage &Img, const MedFunc &Func,
                            const GoFunctionEH &Go, GoSourceFlow &Flow,
                            int64_t VarP) {
  const unsigned Word = getTargetRegInfo(Img.Arch).PointerSize;
  if (!Go.FrameSize || *Go.FrameSize <= 0 || Func.FrameSize <= 0)
    return "its deferred calls have no proven local frame";
  const auto Bottom = -std::min<int64_t>(*Go.FrameSize, Func.FrameSize);
  const auto Bits = *Flow.OpenBits;
  if (Bits < Bottom || Bits >= VarP || Flow.OpenSlotList.empty())
    return "its defer mask lies outside its local frame";
  const auto ValidWord = [&](int64_t At) {
    return At >= Bottom && At <= VarP - Word && At % Word == 0 &&
           !(At <= Bits && Bits < At + Word);
  };
  std::map<int64_t, va_t> Closures;
  for (const int64_t Slot : Flow.OpenSlotList)
    if (!ValidWord(Slot) || !Closures.emplace(Slot, InvalidVA).second)
      return "its deferred closure slots overlap or lie outside the frame";

  std::set<int64_t> SavedWords;
  MedEntryStackOffsets Offsets(Func, Img.Arch, Img.abiFormat());
  MedDefinitionIndex Defs(Func);
  for (const MedBlock &Block : Func.Blocks)
    for (const MedOp &Op : Block.Ops) {
      if (Op.Opcode != NdOp::STORE || Op.NumInputs < 2)
        continue;
      const auto At = Offsets.query(Op.Inputs[0]);
      if (!At || !ValidWord(*At) || Op.Inputs[1].Size != Word)
        continue;
      SavedWords.insert(*At);
      const auto Slot = Closures.find(*At);
      if (Slot == Closures.end())
        continue;
      const auto Address = savedClosure(Defs, Op.Inputs[1], Word);
      if (!Address)
        return "a deferred closure has no static function value";
      if (!*Address)
        continue;
      if (Slot->second != InvalidVA && Slot->second != *Address)
        return "a deferred closure names different functions";
      Slot->second = *Address;
    }

  for (auto I = Go.OpenCodedDefers.rbegin(); I != Go.OpenCodedDefers.rend();
       ++I) {
    const auto &Slot = *I;
    if (!Slot.ArgumentFrameBytes ||
        Slot.Arguments.size() > GoSavedCall::MaxWords ||
        *Slot.ArgumentFrameBytes != Slot.Arguments.size() * Word)
      return "a deferred call has no complete word layout";
    const va_t Closure = Closures.at(VarP + Slot.ClosureOffset);
    const auto Entry = Closure == InvalidVA
                           ? std::nullopt
                           : goStaticClosureFunction(Img, Closure);
    if (!Entry || goFrameArgumentBytes(Img, *Entry) != Slot.ArgumentFrameBytes)
      return "a deferred call has no matching static function";
    GoSavedCall Call;
    Call.Closure = Closure;
    Call.Entry = *Entry;
    Call.Arguments.resize(Slot.Arguments.size());
    for (const auto &Arg : Slot.Arguments) {
      const int64_t At = VarP + Arg.SourceOffset;
      if (Arg.Bytes != Word || Arg.CallOffset % Word ||
          Arg.CallOffset >= *Slot.ArgumentFrameBytes ||
          Call.Arguments[Arg.CallOffset / Word] || !SavedWords.count(At) ||
          Closures.count(At))
        return "a deferred argument has no distinct full-word slot";
      Call.Arguments[Arg.CallOffset / Word] = At;
    }
    Flow.SavedCalls.push_back(std::move(Call));
  }
  return checkSavedWords(Func, Flow, Offsets, Defs, Word);
}

// Read only a complete store reaching this registration in the same block.
// An unknown store, a partial overwrite or an intervening call loses the
// proof. Each registration looks back only as far as the preceding call.
std::optional<MedVar> registeredWord(const MedBlock &Block, size_t Before,
                                     MedEntryStackOffsets &Offsets, int64_t At,
                                     unsigned Bytes) {
  while (Before) {
    const MedOp &Op = Block.Ops[--Before];
    if (Op.Opcode == NdOp::CALL || Op.Opcode == NdOp::INDIR_CALL ||
        (opcodeSupportsMemoryAddressSpace(Op.Opcode) &&
         Op.Opcode != NdOp::LOAD && Op.Opcode != NdOp::STORE))
      break;
    if (Op.Opcode != NdOp::STORE)
      continue;
    if (Op.NumInputs != 2 ||
        Op.MemoryAddressSpace != NdMemoryAddressSpace::Default)
      break;
    const auto Offset = Offsets.query(Op.Inputs[0]);
    const unsigned Width = Op.Inputs[1].Size;
    if (!Offset || !Width)
      break;
    if (*Offset >= At + Bytes || *Offset <= At - Width)
      continue;
    if (*Offset != At || Width != Bytes || Op.PrologueSave || Op.Dead ||
        Op.MemoryOrdering != NdMemoryOrdering::None)
      break;
    return Op.Inputs[1];
  }
  return std::nullopt;
}

// Before the register ABI, a deferred argument frame follows either the
// two outgoing words of deferproc or a _defer record addressed by the sole
// word of deferprocStack. Registration copies the values while those slots
// are live. In a loop the same instruction can save different words on
// every visit.
std::string bindRegisteredDefers(const BinaryImage &Img, const MedFunc &Func,
                                 const GoFunctionEH &Go, GoSourceFlow &Flow) {
  if (Go.UsesOpenCodedDefers || Go.OpenCodedDeferInfo ||
      !Go.OpenCodedDefers.empty())
    return "it mixes registered and open-coded deferred calls";
  if (!Go.FrameSize || *Go.FrameSize <= 0 || Func.FrameSize <= 0)
    return "its registrations have no proven local frame";
  const int64_t Bottom = -std::min<int64_t>(*Go.FrameSize, Func.FrameSize);
  const auto Layout = goStackArgumentLayout(Img.Arch);
  const int64_t Word = Layout.SlotBytes;
  const int64_t Top = -Word; // varp, below the saved frame pointer
  MedEntryStackOffsets Offsets(Func, Img.Arch, Img.abiFormat());
  MedDefinitionIndex Defs(Func);
  size_t Budget = limits::ir::kSourceCallReturnReadWork;
  const auto Stacks = sourceCallStackPointers(Func, Img.Arch, Budget);
  for (const MedBlock &Block : Func.Blocks)
    for (size_t I = 0; I < Block.Ops.size(); ++I) {
      const MedOp &Op = Block.Ops[I];
      if (Op.Opcode != NdOp::CALL)
        continue;
      const auto Call = Flow.Calls.find(Op.Addr);
      if (Call == Flow.Calls.end() ||
          (Call->second != GoSupportCall::DeferProc &&
           Call->second != GoSupportCall::DeferProcStack))
        continue;
      const auto Stack = Stacks.find(&Op);
      const auto SP =
          Stack == Stacks.end() ? std::nullopt : Offsets.query(Stack->second);
      if (!SP || *SP < Bottom || *SP >= Top || *SP % Word || Op.Dead ||
          Op.IsTailCall || Op.DoesNotReturn)
        return "a registered defer has no returning call with a local frame";
      const int64_t Base = *SP + Layout.CallStackBase;
      if (Base > Top - Word)
        return "a defer registration lies outside its outgoing frame";
      const auto Stored = [&](int64_t At, unsigned Bytes) {
        return registeredWord(Block, I, Offsets, At, Bytes);
      };
      GoRegisteredCall R;
      int64_t Arguments;
      if (Call->second == GoSupportCall::DeferProcStack) {
        if (Img.ExceptionMetadata.GoModule->OpenCodedDeferLayout !=
            GoOpenCodedDeferLayout::LegacyEnumerated)
          return "its stack-allocated defer record has no proven layout";
        const auto Pointer = Stored(Base, Word);
        const auto Record = Pointer ? Offsets.query(*Pointer) : std::nullopt;
        if (!Record || *Record < Base + Word || *Record % Word ||
            *Record > Top - GoLegacyDeferArgumentsOffset)
          return "a registered defer has no distinct local record";
        R.SizeSlot = *Record;
        R.ClosureSlot = *Record + static_cast<int64_t>(GoDeferFunctionOffset);
        Arguments = *Record + GoLegacyDeferArgumentsOffset;
      } else {
        R.SizeSlot = Base;
        R.ClosureSlot = Base + Word;
        Arguments = Base + 2 * Word;
      }
      const auto Size = Stored(R.SizeSlot, sizeof(int32_t));
      const auto Bytes =
          Size ? goTrailingFrameBytes(Defs, *Size) : std::nullopt;
      if (!Bytes || *Bytes % Word || *Bytes > GoSavedCall::MaxWords * Word ||
          Arguments > Top - *Bytes)
        return "a registered defer has no complete local argument frame";
      const auto Value = Stored(R.ClosureSlot, Word);
      const auto Closure =
          Value ? savedClosure(Defs, *Value, Word) : std::nullopt;
      const auto Entry = Closure && *Closure
                             ? goStaticClosureFunction(Img, *Closure)
                             : std::nullopt;
      if (!Entry || !goTakesStackArguments(Img, *Entry) ||
          goFrameArgumentBytes(Img, *Entry) != Bytes)
        return "a registered defer has no matching static function";
      R.Saved.Closure = *Closure;
      R.Saved.Entry = *Entry;
      for (int64_t At = Arguments; At < Arguments + *Bytes; At += Word) {
        if (!Stored(At, Word))
          return "a registered defer has no complete argument store";
        R.Saved.Arguments.push_back(At);
      }
      if (!Op.Addr ||
          !Flow.RegisteredCalls.emplace(Op.Addr, std::move(R)).second)
        return "a registered defer has no distinct instruction address";
    }
  if (Flow.RegisteredCalls.empty())
    return "it has no proven defer registrations";
  return {};
}

} // namespace

std::optional<GoSourceFlow> neverd::goSourceFlow(const MedFunc &Func,
                                                 const BinaryImage &Img) {
  const auto &Module = Img.ExceptionMetadata.GoModule;
  if (!Module)
    return std::nullopt;
  // Assembly stubs in a register-ABI module can still use the stack. That
  // does not make their callers or runtime entries pre-register-ABI code.
  const bool Supported = Img.Arch == Arch::X64 || Img.Arch == Arch::AArch64;
  const bool Stack = Supported && Module->StackArguments &&
                     !Module->RegisterArguments &&
                     goTakesStackArguments(Img, Func.Entry);
  const bool Registers =
      Supported && Module->RegisterArguments && !Module->StackArguments;
  if (Registers && !usesGoRegisterArguments(Img, Func.Entry))
    return std::nullopt;
  const GoFunctionEH *Go = Func.ExceptionMetadata && Func.ExceptionMetadata->Go
                               ? &*Func.ExceptionMetadata->Go
                               : nullptr;

  // The calls of the runtime's entries, and of the functions it calls
  // otherwise.
  std::vector<std::pair<std::string, GoSupportCall>> Runtime;
  std::map<va_t, GoSupportCall> Calls;
  std::vector<std::string> Others;
  std::string CallProblem;
  for (const MedBlock &Block : Func.Blocks)
    for (const auto &[Index, Op] : llvm::enumerate(Block.Ops)) {
      if (Op.Opcode == NdOp::INDIR_CALL) {
        Others.emplace_back();
        continue;
      }
      if (Op.Opcode != NdOp::CALL)
        continue;
      std::string Symbol = calleeSymbol(Img, Op);
      if (const auto Kind = goSupportCallFor(Symbol)) {
        if (Stack && CallProblem.empty())
          CallProblem = stackRoutineProblem(Img, Op, Symbol, *Kind);
        if (Registers && *Kind == GoSupportCall::DeferConvert &&
            CallProblem.empty() && !passesDeferRecord(Img, Func, Block, Index))
          CallProblem =
              "its call of " + Symbol + " has no proven defer record argument";
        Runtime.emplace_back(std::move(Symbol), *Kind);
        Calls.emplace(Op.Addr, *Kind);
      } else {
        Others.push_back(std::move(Symbol));
      }
    }
  GoSourceFlow Flow;
  // Whether the function defers, panics or recovers, rather than only
  // allocating or throwing.
  const bool Flows = (Go && Go->DeferReturnOffset) ||
                     llvm::any_of(Runtime, [](const auto &Call) {
                       switch (Call.second) {
                       case GoSupportCall::Panic:
                       case GoSupportCall::Recover:
                       case GoSupportCall::DeferProc:
                       case GoSupportCall::DeferProcStack:
                       case GoSupportCall::DeferReturn:
                       case GoSupportCall::Goexit:
                         return true;
                       default:
                         return false;
                       }
                     });
  // Elsewhere, a function that defers, panics or recovers keeps its readable
  // form, saying why; one that only allocates or throws keeps its calls.
  if (!Registers && !Stack) {
    if (!Flows)
      return std::nullopt;
    Flow.Refusal = "Go defer, panic and recover have no C form: ";
    Flow.Refusal += Supported
                        ? "the function has no proven Go calling convention"
                        : "the support library requires x86-64 or arm64 code";
    return Flow;
  }
  Flow.Calls = std::move(Calls);
  Flow.Defers = Go && Go->DeferReturnOffset;
  Flow.Wrapper = std::binary_search(Module->WrapperEntries.begin(),
                                    Module->WrapperEntries.end(), Func.Entry);
  Flow.Recovers = llvm::any_of(Runtime, [](const auto &Call) {
    return Call.second == GoSupportCall::Recover;
  });
  if (Runtime.empty() && !Flow.Defers && !(Flow.Wrapper && !Others.empty()))
    return std::nullopt;

  auto Refuse = [&](const std::string &Why) {
    Flow.Refusal = "Go defer, panic and recover have no C form: " + Why;
    return Flow;
  };
  if (Registers && !CallProblem.empty())
    return Refuse(CallProblem);
  if (Stack) {
    if (!Flows)
      return std::nullopt;
    if (!Func.StackArgumentsOnly || !goFrameArgumentBytes(Img, Func.Entry))
      return Refuse("its stack arguments are not modeled");
    if (!CallProblem.empty())
      return Refuse(CallProblem);
    if (Flow.Defers) {
      if (llvm::any_of(Runtime, [](const auto &Call) {
            return Call.second == GoSupportCall::DeferProc ||
                   Call.second == GoSupportCall::DeferProcStack;
          })) {
        auto Problem = bindRegisteredDefers(Img, Func, *Go, Flow);
        if (!Problem.empty())
          return Refuse(Problem);
      } else if (!Go->OpenCodedDeferInfo ||
                 !Go->OpenCodedDeferInfo->SlotCountIsExact ||
                 Go->OpenCodedDeferInfo->Layout !=
                     GoOpenCodedDeferLayout::LegacyEnumerated) {
        return Refuse("its stack-ABI deferred calls have no exact slot list");
      }
    }
  }
  for (const std::string &Symbol : Others)
    if (llvm::StringRef(Symbol).starts_with("runtime.defer"))
      return Refuse("it calls " + Symbol +
                    ", which the support library has no routine for");
  for (const auto &[Symbol, Kind] : Runtime)
    if (goSupportCallTakesFrame(Kind) && !Flow.Defers)
      return Refuse("it calls " + Symbol +
                    " but its record names no deferreturn call");
  // A separate register clobber cannot supply recover()'s data word. The
  // stack ABI instead returns an explicit two-word result checked above.
  if (Registers && Flow.Recovers && recoverDataWordRead(Func, Img))
    return Refuse("it reads the data word of recover()'s value");
  // A call of compiled Go code, which takes Go's registers, returns in its
  // argument words only what the view stores there after it: a word its
  // callee writes through their address, as a cgo call's C function writes
  // its result, has no value in C. A flow that defers, panics or recovers
  // then has no executable form. Go assembly returns its results in those
  // words, as the view models (storeGoStackCallResults).
  if (Flows)
    if (const std::optional<GoUnreturnedCallWord> Unreturned =
            goUnreturnedCallWordRead(
                Func, Img.Arch, Img.abiFormat(),
                [&](const MedOp &Call) -> std::optional<GoCallWords> {
                  if (Call.Opcode != NdOp::CALL || !Call.NumInputs ||
                      !Call.Inputs[0].isConst() ||
                      Flow.Calls.count(Call.Addr) ||
                      !isGoCode(Img, Call.Inputs[0].ConstVal))
                    return std::nullopt;
                  const va_t Callee = Call.Inputs[0].ConstVal;
                  const std::optional<uint32_t> Bytes =
                      goFrameArgumentBytes(Img, Callee);
                  if (!Bytes)
                    return std::nullopt;
                  return GoCallWords{*Bytes,
                                     !usesGoRegisterArguments(Img, Callee)};
                })) {
      const Symbol *Named = Img.findSymbolAt(Unreturned->Callee);
      const std::string Callee =
          Named ? cNameOfSymbol(Named->Name, Img.Format, Img.Arch).str()
                : hex(Unreturned->Callee);
      return Refuse("it reads at " + hex(Unreturned->Read) +
                    " a word of the argument words of its call of " + Callee +
                    " at " + hex(Unreturned->Call) +
                    ", which the call returns no value in: the callee writes "
                    "it through their address, as a cgo call's C function "
                    "writes its result");
    }
  if (!Flow.Defers)
    return Flow;

  // A recovery enters the deferreturn path by an exceptional edge from each
  // block that may panic.
  Flow.DeferReturn =
      Func.ExceptionMetadata->CodeRange.Begin + *Go->DeferReturnOffset;
  const MedBlock *Path = nullptr;
  for (const MedBlock &Block : Func.Blocks)
    if (Block.StartAddr == Flow.DeferReturn &&
        llvm::all_of(Block.ExceptionalPreds, [](const ExceptionalEdge &E) {
          return E.Kind == ExceptionalEdgeKind::GoDeferReturn;
        }))
      Path = &Block;
  // A recovery enters it with no value for what joins there, which the path
  // may therefore not read.
  if (!Path || Path == &Func.Blocks.front() || readsJoinAt(Func, *Path))
    return Refuse("its deferreturn path at " + hex(Flow.DeferReturn) +
                  " begins no block without a join");
  Flow.DeferReturnBlock = Path->Id;
  Flow.Shared = !Path->Preds.empty();
  // Where the normal path ends in it too, the path returns.
  if (Flow.Shared &&
      (Path->Ops.empty() || Path->Ops.back().Opcode != NdOp::RETURN))
    return Refuse("its deferreturn path at " + hex(Flow.DeferReturn) +
                  " ends in no return");
  // It reads of the body's values only what the runtime resumes it with.
  auto Seeds = stackPointerSeeds(Func, *Path, Img.Arch);
  if (!Seeds)
    return Refuse("its deferreturn path at " + hex(Flow.DeferReturn) +
                  " reads a value only its body computes");
  Flow.Seeds = std::move(*Seeds);
  if (Go->OpenCodedDeferInfo) {
    const GoOpenCodedDeferInfo &Info = *Go->OpenCodedDeferInfo;
    if (!Stack && Info.Layout == GoOpenCodedDeferLayout::LegacyEnumerated)
      return Refuse("its open-coded deferred calls take arguments, as before "
                    "Go 1.18");
    // The record measures from varp, the word below the entry stack pointer:
    // on x86-64, below the return address it addresses, the saved frame
    // pointer, below which the frame's variables lie. Go's arm64 code keeps
    // its frame pointer's word there too, below the stack pointer, so that
    // its layout mimics x86's (src/runtime/traceback.go).
    constexpr int64_t VarP = -8;
    Flow.OpenBits = VarP - static_cast<int64_t>(Info.DeferBitsOffset);
    if (Info.Layout == GoOpenCodedDeferLayout::Contiguous) {
      Flow.OpenSlots = VarP - static_cast<int64_t>(Info.SlotsOffset);
    } else {
      // Go through 1.21 names each slot, the last deferred call's first
      // (cmd/compile's emitOpenDeferInfo writes them in reverse, for
      // runtime.runOpenDeferFrame to run them in that order).
      const std::vector<GoOpenCodedDefer> &Slots = Go->OpenCodedDefers;
      if (Slots.empty() || Slots.size() > GoOpenCodedDeferInfo::MaxSlots)
        return Refuse("its open-coded deferred calls name " +
                      std::to_string(Slots.size()) + " slots");
      for (auto Slot = Slots.rbegin(); Slot != Slots.rend(); ++Slot)
        Flow.OpenSlotList.push_back(VarP + Slot->ClosureOffset);
      if (Stack) {
        auto Problem = bindStackDefers(Img, Func, *Go, Flow, VarP);
        if (!Problem.empty())
          return Refuse(Problem);
      }
    }
  }
  return Flow;
}
