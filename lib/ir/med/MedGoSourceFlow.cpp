//===- MedGoSourceFlow.cpp - Go defer, panic and recover as C -------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//

#include "neverd/ir/med/MedGoSourceFlow.h"

#include "pass/MedEntryStackOffsets.h"

#include "neverd/ir/Limits.h"
#include "neverd/ir/TargetRegInfo.h"
#include "neverd/ir/low/GoCallContract.h"
#include "neverd/ir/med/IndirectCallSlot.h"
#include "neverd/ir/med/MedGoResults.h"
#include "neverd/lift/AArch64/AArch64Regs.h"
#include "neverd/lift/X86/X86Regs.h"
#include "neverd/loader/BinaryImage.h"
#include "neverd/loader/SymbolDecoration.h"

#include "llvm/ADT/STLExtras.h"
#include "llvm/ADT/StringExtras.h"

#include <algorithm>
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
  // A join where the path begins is no read: one an operation reads has no
  // offset below (readsJoinAt refuses it first).
  std::vector<std::pair<MedVar, int64_t>> Seeds;
  std::set<Key> Defined, Seeded;
  for (const MedOp &Op : Path.Ops) {
    for (unsigned I = 0; I < Op.NumInputs; ++I) {
      const MedVar &Input = Op.Inputs[I];
      if (Input.isConst() || Input.Id < 0 || Defined.count(KeyOf(Input)) ||
          Seeded.count(KeyOf(Input)))
        continue;
      // The intrinsic's constant first operand names it, not a value.
      if (Op.Opcode == NdOp::INTRINSIC && I == 0)
        continue;
      // The entry stack pointer is the frame's own, set before anything
      // runs.
      if (Input.Kind == MedVar::Reg && Input.RegOff == StackPointer &&
          Input.SSAVer == 0)
        continue;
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

// A name alone cannot establish the split between the arguments and the
// results in a Go stack frame. Check the recorded frame and the value the
// call actually defines. Each C view also checks its final argument count.
std::string stackRoutineProblem(const BinaryImage &Img, const MedOp &Op,
                                const std::string &Name, GoSupportCall Kind) {
  const auto Layout = goStackRoutine(Kind);
  if (!Layout ||
      (Kind == GoSupportCall::Malloc && Name != "runtime.mallocgc") ||
      (Kind == GoSupportCall::Throw && Name != "runtime.throw"))
    return "its call of " + Name + " has no stack-ABI routine";
  const auto Target = Op.Inputs[0].ConstVal;
  const unsigned Word = getTargetRegInfo(Img.Arch).PointerSize;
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
  for (unsigned I = 0; I < limits::ir::kGoDeferClosureSteps; ++I) {
    if (V.isConst() && !V.ConstVal)
      return 0;
    if (V.Size != Word)
      return std::nullopt;
    if (V.isConst()) {
      if (V.Provenance == ConstantAddressProvenance::Scalar ||
          V.Provenance == ConstantAddressProvenance::AddressFragment)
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
  std::string StackProblem;
  for (const MedBlock &Block : Func.Blocks)
    for (const MedOp &Op : Block.Ops) {
      if (Op.Opcode == NdOp::INDIR_CALL) {
        Others.emplace_back();
        continue;
      }
      if (Op.Opcode != NdOp::CALL)
        continue;
      std::string Symbol = calleeSymbol(Img, Op);
      if (const auto Kind = goSupportCallFor(Symbol)) {
        if (Stack && StackProblem.empty())
          StackProblem = stackRoutineProblem(Img, Op, Symbol, *Kind);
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
  if (Stack) {
    if (!Flows)
      return std::nullopt;
    if (!Func.StackArgumentsOnly || !goFrameArgumentBytes(Img, Func.Entry))
      return Refuse("its stack arguments are not modeled");
    if (Flow.Defers &&
        (!Go->OpenCodedDeferInfo || !Go->OpenCodedDeferInfo->SlotCountIsExact ||
         Go->OpenCodedDeferInfo->Layout !=
             GoOpenCodedDeferLayout::LegacyEnumerated))
      return Refuse("its stack-ABI deferred calls have no exact slot list");
    if (!StackProblem.empty())
      return Refuse(StackProblem);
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
