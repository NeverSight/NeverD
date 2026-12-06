//===- RegistrationConditionalCallee.cpp - Bound original SEH helpers -----===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// Check invocation-specific SEH frame inputs and bounded effects.

#include "RegistrationABIPrivate.h"
#include "RegistrationCRTFrame.h"
#include "RegistrationCallFault.h"
#include "RegistrationJumpRuntime.h"
#include "RegistrationOrdinaryGraph.h"
#include "RegistrationOriginalImage.h"
#include "RegistrationProcessEffects.h"
#include "RegistrationSEHPrivateCall.h"
#include "RegistrationSourceCall.h"
#include "RegistrationStateSolver.h"

#include "neverd/Limits.h"
#include "neverd/ir/Limits.h"
#include "neverd/ir/low/CFGBuilder.h"
#include "neverd/ir/low/RegistrationSharedCall.h"
#include "neverd/lift/X86/X86Regs.h"
#include "neverd/loader/ReadOnlyBytes.h"
#include "neverd/support/BinaryEncoding.h"

#include "llvm/ADT/ScopeExit.h"
#include "llvm/ADT/SmallVector.h"

#include <algorithm>
#include <bit>

namespace neverd::registration_state {

namespace {
struct SEH4EntryCalls {
  std::optional<coff_loader::X86SEH4PrologueCall> Entry;
  std::vector<coff_loader::X86SEH4EpilogueCall> Exits;
  size_t WorkUsed = 0;

  SEH4EntryCalls(const BinaryImage &Image, const LowFunc &Function)
      : Entry(getCheckedX86RegistrationSEH4ProloguePrefix(Image, Function)) {
    if (!Entry)
      return;
    for (const auto &Block : Function.Blocks)
      for (const auto &Op : Block.Ops) {
        if (!registration_abi::chargeCalleeWork(WorkUsed, 1)) {
          Entry.reset();
          Exits.clear();
          return;
        }
        if (Op.Opcode == NdOp::CALL && Op.Addr != Entry->CallVA)
          if (const auto Exit = coff_loader::getCheckedX86SEH4EpilogueCall(
                  Image, *Function.ExceptionMetadata, Op.Addr)) {
            if (Exits.size() == limits::kMaxRegistrationEHRecords) {
              Entry.reset();
              Exits.clear();
              return;
            }
            Exits.push_back(*Exit);
          }
      }
  }
};

struct SEHCookieInputs {
  va_t CookieVA = 0;
  va_t CheckVA = 0;
};

// Authenticate image identities here. The state solver remains responsible
// for initialization, slot separation and the live cookie at each transfer.
SEHCookieInputs getSEHCookieInputs(const BinaryImage &Image,
                                   const ExceptionFunction &EH) {
  SEHCookieInputs Inputs;
  if (EH.Personality != ExceptionPersonality::ExceptHandler4 ||
      !EH.Registration)
    return Inputs;
  if (Image.DynInfo.SecurityCookieRVA && Image.Base <= UINT32_MAX - 3 &&
      Image.DynInfo.SecurityCookieRVA <= UINT32_MAX - 3 - Image.Base)
    Inputs.CookieVA = Image.Base + Image.DynInfo.SecurityCookieRVA;
  if (EH.Registration->GSCookieOffset != -2)
    if (auto Check =
            coff_loader::getCheckedX86EH4CookieCheck(Image, EH.PersonalityVA);
        Check &&
        coff_loader::hasCheckedX86CookieCheckSuccessPath(Image, *Check))
      Inputs.CheckVA = *Check;
  return Inputs;
}

struct BoundSEHGraph {
  LowFunc Function;
  std::vector<RegistrationCalleeStackContract> Stacks;
  std::vector<RegistrationLocalUnwindContract> Unwinds;
  std::vector<RegistrationSEHControlContract> Controls;
};

using BoundSEHGraphs = std::map<va_t, BoundSEHGraph>;

std::optional<BoundSEHGraph> prepareBoundSEHGraph(const BinaryImage &Image,
                                                  va_t Target, size_t &Work) {
  Decoder Dec;
  if (!Dec.init(Image))
    return std::nullopt;
  RegistrationCallCalleeIndex Index(Image, &Work);
  // The invocation solver derives EH3 searches and unwinds from the physical
  // roots with the actual incoming words. EH4 also checks its shared entry.
  auto Function = registration_abi::buildPhysicalRegistrationGraph(
      Image, Dec, Target, Index, [](const LowFunc &Body) {
        const auto &Metadata = *Body.ExceptionMetadata;
        return Metadata.Personality == ExceptionPersonality::ExceptHandler3 &&
               Metadata.ParseStatus == ExceptionParseStatus::Complete &&
               Metadata.CodeRange.Begin == Body.Entry && !Metadata.Cxx &&
               !Metadata.Registration->RealignedFrame;
      });
  if (!Function.hasCompleteLiftCoverage() ||
      !registration_abi::chargeDecodedCallee(Work, Function))
    return std::nullopt;
  for (const auto &Block : Function.Blocks)
    for (const auto &Insn : Block.InstructionBoundaries) {
      if (!registration_abi::chargeCalleeWork(Work, 1) ||
          !registration_abi::hasImmutableCalleeInstruction(Image, Insn, Dec))
        return std::nullopt;
      if (Insn.Control == LowInstructionControl::Return) {
        const auto Byte = readImmutableCodeBytes(Image, Insn.Address, 1);
        if (!Byte || (*Byte)[0] != 0xc3 || Insn.Size != 1)
          return std::nullopt;
      }
    }
  auto Stacks = Index.stackContracts(Function);
  auto Unwinds = Index.localUnwindContracts(Function);
  auto Controls = Index.sehControlContracts(Function);
  if (!Stacks || !Unwinds || !Controls)
    return std::nullopt;
  return BoundSEHGraph{std::move(Function), std::move(*Stacks),
                       std::move(*Unwinds), std::move(*Controls)};
}

std::optional<BoundCalleeEffect>
proveBoundSEHCalleeImpl(const BinaryImage &Image, const BinaryImage &CallImage,
                        const LowOp &Op, const FrameState &Parent, size_t &Work,
                        const std::map<int32_t, SEHJumpCapture> *Captures,
                        const std::set<int32_t> *Initialized,
                        OriginalImageFrameProof *OriginalImage,
                        std::optional<uint32_t> CallerRelease = std::nullopt,
                        bool *NeedsCompactBorrow = nullptr,
                        const std::set<va_t> *LiveRuntimeSlots = nullptr,
                        bool SearchEnclosing = false,
                        BoundSEHGraphs *Graphs = nullptr) {
  if (Op.Opcode != NdOp::CALL || Op.NumInputs != 1 || !Op.Inputs[0].isConst() ||
      Op.Inputs[0].Size != 4 || Op.Seq < 0 ||
      Op.MemoryAddressSpace != NdMemoryAddressSpace::Default ||
      Op.MemoryOrdering != NdMemoryOrdering::None)
    return std::nullopt;
  const va_t Target = Op.Inputs[0].Offset;
  const auto *EH = Image.ExceptionMetadata.findFunction(Target);
  if (!EH || !EH->Registration || EH->Cxx || EH->Registration->RealignedFrame ||
      EH->CodeRange.Begin != Target ||
      (EH->Personality != ExceptionPersonality::ExceptHandler3 &&
       EH->Personality != ExceptionPersonality::ExceptHandler4))
    return std::nullopt;
  if (!registration_abi::chargeCalleeWork(Work, 5))
    return std::nullopt;
  const auto Call = readImmutableCodeBytes(CallImage, Op.Addr, 5);
  if (!Call || (*Call)[0] != 0xe8 || Op.Addr > UINT32_MAX - 5 ||
      uint32_t(Op.Addr + 5 + int64_t(readLE<int32_t>(Call->data() + 1))) !=
          Target)
    return std::nullopt;
  const auto SP =
      Parent.Registers[x86reg::RSP / x86reg::GeneralRegStride].Offset;
  constexpr int32_t MaxArg =
      limits::ir::kRegistrationConditionalCalleeProveBoundSEHCalleeArgLimit;
  if (!SP || *SP < INT32_MIN + 8 || *SP > INT32_MAX - MaxArg)
    return std::nullopt;
  const int64_t Base = int64_t(*SP) - 8;
  ConditionalFrame Inputs;
  std::set<SEHExceptionOrigin> EnclosingSearches;
  if (SearchEnclosing)
    Inputs.EnclosingSearches = &EnclosingSearches;
  // This invocation publishes nothing unless its complete body is proved.
  // A refused input or transfer cannot be repaired by another path.
  Inputs.StopOnRefusal = true;
  Inputs.EntryImportsIntact = Inputs.EntryJumpBindingsIntact =
      Parent.ImportBindingsIntact;
  Inputs.Work = Work;
  auto AccountWork = llvm::scope_exit([&] { Work = Inputs.Work; });
  llvm::SmallVector<int32_t, 2> DeferredArguments;
  const int32_t LastArg = CallerRelease ? int32_t(*CallerRelease) + 4 : MaxArg;
  for (int32_t Arg = 8; Arg <= LastArg; Arg += 4) {
    const auto Cell = registration_abi::readCallerFrameWord(
        Parent, *SP + (Arg - 8), Initialized, Inputs.Work);
    if (!Cell)
      continue;
    const auto &Value = *Cell;
    if (!Value.MayBeFrame) {
      Inputs.Arguments.emplace(Arg, Value);
      continue;
    }
    if (!Value.Offset || Value.ReturnPC || Value.CallbackAddress ||
        Value.SEHException)
      continue;
    if (Captures)
      if (const auto Capture = Captures->find(*Value.Offset);
          Capture != Captures->end() &&
          hasSEHJumpCapture(Parent, Capture->second)) {
        FrameValue Buffer;
        Buffer.MayBeFrame = true;
        Buffer.JumpCapture = Capture->second.Call;
        Inputs.Arguments.emplace(Arg, Buffer);
        Inputs.JumpBuffers.emplace(Capture->second.Call, Capture->second);
        continue;
      }
    const auto Object = registration_abi::readCallerFrameWord(
        Parent, *Value.Offset, Initialized, Inputs.Work);
    const int64_t Offset = int64_t(*Value.Offset) - Base;
    if (Captures &&
        !registration_abi::chargeCalleeWork(Inputs.Work, Captures->size()))
      return std::nullopt;
    if (Captures && llvm::any_of(*Captures, [&](const auto &Entry) {
          const int64_t Begin = Entry.second.BufferOffset;
          return int64_t(*Value.Offset) <
                     Begin + RegistrationSEHJumpCapture::BufferBytes &&
                 Begin < int64_t(*Value.Offset) + 4;
        }))
      continue;
    if (!Object || Object->MayBeFrame || *Value.Offset < *SP ||
        Offset > INT32_MAX - 4 || int64_t(*Value.Offset) + 4 > -24)
      continue;
    if (Offset < 8 + CallerRelease.value_or(MaxArg)) {
      if (NeedsCompactBorrow && Offset >= Arg + 4)
        DeferredArguments.push_back(Arg);
      continue;
    }
    // A closer borrow uses the original caller's physical argument layout.
    if (Offset < 8 + MaxArg)
      Inputs.NativeFramePrivate = false;
    Inputs.Arguments.emplace(Arg, FrameValue::frame(int32_t(Offset)));
    Inputs.Objects.push_back({int32_t(Offset), int32_t(Offset + 4)});
    Inputs.ObjectCells.emplace(int32_t(Offset), *Object);
  }
  // With only deferred pointers, the ordinary body can still ignore them or
  // refuse a different input. Retry only for the word its transfer requests.
  if (Inputs.Arguments.empty() && DeferredArguments.empty())
    return std::nullopt;
  if (OriginalImage) {
    Inputs.EvaluateOriginalImage =
        [&](const LowOp &Op, const FrameTransfer &Transfer, size_t &Used,
            bool Cookie) -> std::optional<FrameValue> {
      if (Cookie) {
        if (!OriginalImage->recordCookieRead(Op, Transfer, Used))
          Inputs.Complete = false;
        return std::nullopt;
      }
      return OriginalImage->evaluate(Op, Transfer, Used);
    };
    Inputs.ProveImageMemory = [&](va_t Address, uint16_t Width, bool Write,
                                  size_t &Used) {
      return !Write && OriginalImage->permitsRead(Address, Width, Used);
    };
  }
  Inputs.ProveCall = [&](const LowOp &Call, const FrameState &State,
                         const std::set<int32_t> &Initialized)
      -> std::optional<ConditionalCallResult> {
    ConditionalCallResult Invocation;
    BoundPlainCalleeEffect Plain;
    if (!registration_abi::hasConditionalCallFrame(
            Image, Call, State, Inputs.Work, &Initialized, nullptr,
            OriginalImage ? &Plain : nullptr, OriginalImage, &Invocation))
      return std::nullopt;
    return Invocation;
  };
  std::optional<BoundSEHGraph> LocalGraph;
  const BoundSEHGraph *Graph = nullptr;
  if (Graphs && EH->Personality == ExceptionPersonality::ExceptHandler3) {
    if (!registration_abi::chargeCalleeWork(Inputs.Work,
                                            1 + std::bit_width(Graphs->size())))
      return std::nullopt;
    if (auto It = Graphs->find(Target); It != Graphs->end())
      Graph = &It->second;
  } else
    Graphs = nullptr;
  if (!Graph) {
    LocalGraph = prepareBoundSEHGraph(Image, Target, Inputs.Work);
    if (!LocalGraph)
      return std::nullopt;
    Graph = &*LocalGraph;
    if (Graphs && Graphs->size() < limits::kMaxRegistrationEHRecords)
      Graph = &Graphs->emplace(Target, std::move(*LocalGraph)).first->second;
  }
  const auto &Function = Graph->Function;
  if (OriginalImage && !OriginalImage->recordCode(Function, Inputs.Work))
    return std::nullopt;
  SEHPrivateCallProof PrivateCalls(Image, Function);
  SEHJumpRuntime Jumps;
  if (SearchEnclosing)
    Jumps.PlainReadFault = [&](const LowOp &Call, const FrameState &State,
                               const std::set<int32_t> &Initialized,
                               size_t &Used) {
      return checkedPlainCallReadFault(Image, Function, Call, State,
                                       Initialized, Used, &Inputs.ObjectCells,
                                       &Inputs.Reads);
    };
  Jumps.OpaqueStack = [&](const LowOp &Op, size_t &Work) {
    return PrivateCalls.opaqueStackPop(Op, Work);
  };
  Jumps.DirectCall = [&](const LowOp &Op, size_t &Work) {
    return checkedRegistrationDirectCall(Image, Function, Op, Work) != nullptr;
  };
  bool HasInterlocked = false, HasSleep = false;
  for (const auto &Imported : Image.Imports) {
    const bool Atomic = registration_abi::isCheckedRegistrationInterlockedSlot(
        Image, Imported.IATAddr);
    const bool Sleep = registration_abi::isCheckedRegistrationSleepSlot(
        Image, Imported.IATAddr);
    HasInterlocked |= Atomic;
    HasSleep |= Sleep;
    if (checkedJumpRuntime(Image, Imported.IATAddr, true) ||
        isCheckedControlFPSlot(Image, Imported.IATAddr) ||
        registration_abi::isCheckedRegistrationStartupInfoSlot(
            Image, Imported.IATAddr) ||
        registration_abi::isCheckedRegistrationHeapTerminationSlot(
            Image, Imported.IATAddr) ||
        Atomic || Sleep ||
        registration_abi::isCheckedRegistrationRaiseSlot(Image,
                                                         Imported.IATAddr))
      Jumps.ImportSlots.insert(Imported.IATAddr);
  }
  if (!Inputs.EntryImportsIntact && LiveRuntimeSlots) {
    const size_t SlotLookupWork = 1 + std::bit_width(LiveRuntimeSlots->size());
    if (!registration_abi::chargeCalleeWork(Inputs.Work,
                                            Jumps.ImportSlots.size() +
                                                LiveRuntimeSlots->size() + 1))
      return std::nullopt;
    Inputs.EntryJumpBindingsIntact =
        !LiveRuntimeSlots->empty() &&
        std::includes(LiveRuntimeSlots->begin(), LiveRuntimeSlots->end(),
                      Jumps.ImportSlots.begin(), Jumps.ImportSlots.end());
    for (const auto &Unwind : Graph->Unwinds) {
      if (!Inputs.EntryJumpBindingsIntact)
        break;
      if (!registration_abi::chargeCalleeWork(Inputs.Work, SlotLookupWork))
        return std::nullopt;
      if (Unwind.ImportSlot && !LiveRuntimeSlots->contains(Unwind.ImportSlot))
        Inputs.EntryJumpBindingsIntact = false;
    }
  }
  Jumps.Resume = [&](const LowOp &Resume, size_t &Used) {
    const auto Binding = checkedJumpRuntimeCall(Image, Function, Resume, Used);
    return Binding && Binding->Routine == JumpRuntimeBinding::Kind::Resume;
  };
  Jumps.Raise = [&](const LowOp &Raise, const FrameState &State, size_t &Used) {
    return registration_abi::hasClosedRegistrationRaise(Image, Raise, State) &&
           registration_abi::chargeCalleeWork(Used, 10);
  };
  Jumps.ControlFP = [&](const LowOp &Op, size_t &Used) {
    return isCheckedControlFPCall(Image, Op, Used);
  };
  Jumps.StartupInfo = [&](const LowOp &Op, size_t &Used) {
    return registration_abi::isCheckedRegistrationStartupInfoCall(Image, Op,
                                                                  Used);
  };
  Jumps.HeapTermination = [&](const LowOp &Op, size_t &Work) {
    return registration_abi::isCheckedRegistrationHeapTerminationCall(Image, Op,
                                                                      Work);
  };
  if (HasInterlocked)
    Jumps.Interlocked = [&](const LowOp &Op, size_t &Work) {
      return registration_abi::isCheckedRegistrationInterlockedCall(Image, Op,
                                                                    Work);
    };
  if (HasSleep)
    Jumps.Sleep = [&](const LowOp &Op, size_t &Work) {
      return registration_abi::isCheckedRegistrationSleepCall(Image, Op, Work);
    };
  Jumps.ImageMemory = [&](va_t Address, uint16_t Width, bool Write,
                          size_t &Used) {
    return registration_abi::hasSEHCallbackImageMemory(Image, Address, Width,
                                                       Write, Used);
  };
  const auto Cookies = getSEHCookieInputs(Image, *EH);
  const SEH4EntryCalls Shared(Image, Function);
  if (!registration_abi::chargeCalleeWork(Inputs.Work, Shared.WorkUsed))
    return std::nullopt;
  RegistrationStateSolver Solver(
      Function, Cookies.CookieVA, Cookies.CheckVA, nullptr, nullptr,
      &Graph->Stacks, &Graph->Unwinds, &Graph->Controls, &Inputs, nullptr,
      &Jumps, nullptr, nullptr, nullptr,
      Shared.Entry ? &*Shared.Entry : nullptr, &Shared.Exits);
  const auto States = Solver.run();
  if (!registration_abi::chargeCalleeWork(Inputs.Work, Solver.workUsed()))
    return std::nullopt;
  if (NeedsCompactBorrow && Inputs.MissingInputWord &&
      registration_abi::chargeCalleeWork(Inputs.Work, DeferredArguments.size()))
    *NeedsCompactBorrow =
        llvm::is_contained(DeferredArguments, *Inputs.MissingInputWord);
  if (!States.Complete || !States.CallbackStatesComplete ||
      !States.RegistrationLifetimeComplete || !States.ChainOperationsComplete ||
      !Inputs.Complete ||
      (EH->Personality == ExceptionPersonality::ExceptHandler4 &&
       !States.SecurityCookiesComplete))
    return std::nullopt;
  if (OriginalImage && Shared.Entry) {
    if (!OriginalImage->recordProtocol(Shared.Entry->Caller,
                                       Shared.Entry->AbsoluteOperands,
                                       Inputs.Work) ||
        !OriginalImage->recordProtocol(
            Shared.Entry->Helper, Shared.Entry->AbsoluteOperands, Inputs.Work))
      return std::nullopt;
    for (const auto &Exit : Shared.Exits)
      if (!OriginalImage->recordProtocol(Exit.Caller, {}, Inputs.Work) ||
          !OriginalImage->recordProtocol(Exit.Helper, {}, Inputs.Work))
        return std::nullopt;
  }
  // Filter/finally returns belong to runtime invocations. They cannot prove
  // an ordinary returning call when the helper's own epilogue does not return.
  bool HasParentReturn = false;
  for (const auto &Block : Function.Blocks) {
    const auto State = llvm::find_if(States.Blocks, [&](const auto &Record) {
      return Record.BlockId == Block.Id && Record.Reached &&
             !Record.CallbackOnly;
    });
    if (State == States.Blocks.end())
      continue;
    HasParentReturn |= llvm::any_of(Block.Ops, [](const LowOp &Return) {
      return Return.Opcode == NdOp::RETURN;
    });
  }
  if (!HasParentReturn && Inputs.JumpResumes.empty() &&
      EnclosingSearches.empty())
    return std::nullopt;
  BoundCalleeEffect Effect;
  Effect.EnclosingSearches = std::move(EnclosingSearches);
  Effect.HasOrdinaryReturn = HasParentReturn;
  if (HasParentReturn != !Inputs.ReturnValues.empty() ||
      !registration_abi::chargeCalleeWork(Inputs.Work,
                                          Inputs.ReturnValues.size()))
    return std::nullopt;
  for (const auto &[Identity, Value] : Inputs.ReturnValues) {
    const auto Projected = projectX86CallReturnValue(Value);
    Effect.ReturnValue =
        Effect.ReturnValue ? join(*Effect.ReturnValue, Projected) : Projected;
  }
  for (const auto &[Begin, End] : Inputs.Reads)
    Effect.Reads.push_back({int32_t(Base + Begin), int32_t(Base + End)});
  for (const auto &[Begin, End] : Inputs.Writes)
    Effect.Writes.push_back({int32_t(Base + Begin), int32_t(Base + End)});

  const auto ProjectWords = [&](const std::map<int32_t, uint32_t> &Words,
                                std::map<int32_t, uint32_t> &CallerWords) {
    if (Words.empty())
      return true;
    for (const auto &[Begin, End] : Inputs.Writes) {
      if (End - Begin != 4)
        continue;
      if (!registration_abi::chargeCalleeWork(Inputs.Work, Words.size()))
        return false;
      if (auto It = Words.find(Begin); It != Words.end())
        CallerWords.emplace(int32_t(Base + Begin), It->second);
    }
    return true;
  };
  if (!ProjectWords(Inputs.NormalReturnWords, Effect.NormalReturnWords))
    return std::nullopt;
  for (const auto &[Identity, Resume] : Inputs.JumpResumes) {
    BorrowedJumpResume Bound{
        Resume.Address, Resume.Seq, Resume.CaptureCall, Resume.Value, {}};
    for (const auto &[Invocation, Words] : Resume.ObjectWords)
      if (!registration_abi::chargeCalleeWork(Inputs.Work, 1) ||
          !ProjectWords(Words, Bound.ObjectWords[Invocation]))
        return std::nullopt;
    Effect.JumpResumes.push_back(std::move(Bound));
  }
  if (Inputs.NativeFramePrivate) {
    auto &Native = Effect.NativeCall.emplace();
    Native.Address = Op.Addr;
    Native.OpSeq = Op.Seq;
    Native.TargetVA = Target;
    Native.StackOffset = *SP;
    Native.HasOrdinaryReturn = HasParentReturn;
    if (!OriginalImage && Effect.ReturnValue && Effect.ReturnValue->Constant &&
        *Effect.ReturnValue ==
            FrameValue::constant(*Effect.ReturnValue->Constant))
      Native.ConstantReturn = Effect.ReturnValue->Constant;
  }
  auto &Arguments = Effect.NativeCall ? Effect.NativeCall->Arguments
                                      : Effect.SourceOnlyArguments;
  if (!Inputs.UsedArguments.empty())
    Arguments.resize((*Inputs.UsedArguments.rbegin() - 8) / 4 + 1);
  for (const auto Offset : Inputs.UsedArguments) {
    const auto &Value = Inputs.Arguments.at(Offset);
    auto &Argument = Arguments[(Offset - 8) / 4];
    using Kind = RegistrationSEHBoundArgument::Kind;
    if (Value.JumpCapture) {
      Argument.ArgumentKind = Kind::JumpBuffer;
      Argument.Capture = *Value.JumpCapture;
    } else if (Value.Offset) {
      Argument.ArgumentKind = Kind::Object;
      Argument.Offset = int32_t(Base + *Value.Offset);
    } else {
      Argument.ArgumentKind = Kind::Scalar;
      Argument.Offset = *SP + (Offset - 8);
    }
  }
  return Effect;
}
std::optional<BoundCalleeEffect>
proveBoundSEHCalleeInGraph(const BinaryImage &Image, const LowOp &Op,
                           const FrameState &Parent, size_t &Work,
                           const std::map<int32_t, SEHJumpCapture> *Captures,
                           const std::set<int32_t> *Initialized,
                           const std::set<va_t> *LiveRuntimeSlots,
                           bool SearchEnclosing, BoundSEHGraphs *Graphs) {
  bool NeedsCompactBorrow = false;
  auto Effect = proveBoundSEHCalleeImpl(
      Image, Image, Op, Parent, Work, Captures, Initialized, nullptr,
      std::nullopt, &NeedsCompactBorrow, LiveRuntimeSlots, SearchEnclosing,
      Graphs);
  if (Effect || !NeedsCompactBorrow)
    return Effect;
  // Retry only when the ordinary frame is missing a particular borrow that
  // the caller's cleanup can bound. Unrelated refusals remain conclusive.
  const auto Release =
      registration_abi::checkedCallerRelease(Image, Op.Addr, Work);
  if (!Release)
    return std::nullopt;
  return proveBoundSEHCalleeImpl(Image, Image, Op, Parent, Work, Captures,
                                 Initialized, nullptr, Release, nullptr,
                                 LiveRuntimeSlots, SearchEnclosing, Graphs);
}
} // namespace

std::optional<BoundCalleeEffect> proveBoundSEHCallee(
    const BinaryImage &Image, const LowOp &Op, const FrameState &Parent,
    size_t &Work, const std::map<int32_t, SEHJumpCapture> *Captures,
    const std::set<int32_t> *Initialized,
    const std::set<va_t> *LiveRuntimeSlots, bool SearchEnclosing) {
  return proveBoundSEHCalleeInGraph(Image, Op, Parent, Work, Captures,
                                    Initialized, LiveRuntimeSlots,
                                    SearchEnclosing, nullptr);
}

namespace {
std::optional<OriginalImageSEHInvocation>
proveOriginalImageSEHCallee(const BinaryImage &Image,
                            const BinaryImage &CallImage, const LowOp &Op,
                            const FrameState &Parent, size_t &Work,
                            const std::set<int32_t> *Initialized) {
  OriginalImageFrameProof Original(Image);
  auto Effect = proveBoundSEHCalleeImpl(Image, CallImage, Op, Parent, Work,
                                        nullptr, Initialized, &Original);
  if (!Effect || !Effect->HasOrdinaryReturn || !Effect->NativeCall ||
      !Effect->Reads.empty() || !Effect->Writes.empty() ||
      !Effect->JumpResumes.empty() || !Effect->ReturnValue)
    return std::nullopt;
  const auto &Returned = *Effect->ReturnValue;
  OriginalImageSEHInvocation Result;
  if (Returned.Constant && Returned == FrameValue::constant(*Returned.Constant))
    Result.ReturnValue = *Returned.Constant;
  else if (Returned.PartialLowByte)
    Result.ReturnValue = *Returned.PartialLowByte;
  else
    return std::nullopt;
  Result.Call = std::move(*Effect->NativeCall);
  for (const auto &Argument : Result.Call.Arguments) {
    using Kind = RegistrationSEHBoundArgument::Kind;
    if (!registration_abi::chargeCalleeWork(Work, 1))
      return std::nullopt;
    if (Argument.ArgumentKind == Kind::Unused)
      continue;
    if (Argument.ArgumentKind != Kind::Scalar)
      return std::nullopt;
    const auto Value = registration_abi::readCallerFrameWord(
        Parent, Argument.Offset, Initialized, Work);
    if (!Value)
      return std::nullopt;
    if (Value->ImageAddress) {
      if (*Value != FrameValue::imageAddress(*Value->ImageAddress) ||
          !Original.recordAddress(*Value->ImageAddress, Work))
        return std::nullopt;
    } else if (!Value->Constant ||
               *Value != FrameValue::constant(*Value->Constant))
      return std::nullopt;
    Result.Arguments.emplace(Argument.Offset, *Value);
  }
  if (!registration_abi::chargeCalleeWork(Work, Original.addresses().size() +
                                                    Original.reads().size() +
                                                    Original.code().size()))
    return std::nullopt;
  for (const auto &[Address, Read] : Original.reads()) {
    if (!Read)
      continue;
    if (!registration_abi::chargeCalleeWork(Work, Read->Bytes.size()))
      return std::nullopt;
    Result.Reads.emplace(Address, *Read);
  }
  for (const auto &[Address, Bytes] : Original.code()) {
    if (!registration_abi::chargeCalleeWork(Work, Bytes.size()))
      return std::nullopt;
    Result.Code.emplace(Address, Bytes);
  }
  if (!registration_abi::chargeCalleeWork(
          Work, Original.readAddressIdentities().size()))
    return std::nullopt;
  Result.ReadAddressIdentities = Original.readAddressIdentities();
  if (!registration_abi::chargeCalleeWork(
          Work, Original.protocolOperands().size() +
                    Original.codeOperands().size() +
                    Original.cookieReadAddressIdentities().size()))
    return std::nullopt;
  Result.ProtocolOperands = Original.protocolOperands();
  Result.CodeOperands = Original.codeOperands();
  Result.CookieReadAddressIdentities = Original.cookieReadAddressIdentities();
  for (const auto &[Address, Bytes] : Original.protocolCode()) {
    if (!registration_abi::chargeCalleeWork(Work, Bytes.size() + 1))
      return std::nullopt;
    Result.ProtocolCode.emplace(Address, Bytes);
  }
  Result.Addresses = Original.addresses();
  return Result;
}
} // namespace

std::optional<OriginalImageSEHInvocation>
proveBoundOriginalImageSEHCallee(const BinaryImage &Image, const LowOp &Op,
                                 const FrameState &Parent, size_t &Work,
                                 const std::set<int32_t> *Initialized) {
  return proveOriginalImageSEHCallee(Image, Image, Op, Parent, Work,
                                     Initialized);
}

std::optional<OriginalImageSEHReplay>
replayBoundOriginalImageSEHCallee(const BinaryImage &Original,
                                  const BinaryImage &Candidate, const LowOp &Op,
                                  const FrameState &Parent, size_t &Work,
                                  const std::set<int32_t> *Initialized) {
  const auto IsPE32 = [](const BinaryImage &Image) {
    return Image.Arch == Arch::X86 && Image.Bits == Bitness::Bits32 &&
           Image.Format == BinaryFormat::COFF && !Image.IsRelocatable &&
           Image.Base <= UINT32_MAX;
  };
  if (!IsPE32(Original) || !IsPE32(Candidate) ||
      Original.Base != Candidate.Base)
    return std::nullopt;
  auto Before = proveOriginalImageSEHCallee(Original, Original, Op, Parent,
                                            Work, Initialized);
  // Replay certifies a full scalar return for both images.
  if (!Before || !std::holds_alternative<uint32_t>(Before->ReturnValue))
    return std::nullopt;
  auto After = proveOriginalImageSEHCallee(Candidate, Original, Op, Parent,
                                           Work, Initialized);
  if (!After)
    return std::nullopt;
  for (const auto *Proof : {&*Before, &*After}) {
    if (!registration_abi::chargeCalleeWork(
            Work, Proof->Call.Arguments.size() + Proof->Arguments.size() + 1))
      return std::nullopt;
    for (const auto *Code : {&Proof->Code, &Proof->ProtocolCode})
      for (const auto &[Address, Bytes] : *Code)
        if (!registration_abi::chargeCalleeWork(Work, Bytes.size() + 1))
          return std::nullopt;
    if (!registration_abi::chargeCalleeWork(Work,
                                            Proof->ProtocolOperands.size()))
      return std::nullopt;
  }
  if (Before->Call != After->Call || Before->Arguments != After->Arguments ||
      Before->ReturnValue != After->ReturnValue ||
      Before->Code != After->Code ||
      Before->ProtocolCode != After->ProtocolCode ||
      Before->ProtocolOperands != After->ProtocolOperands)
    return std::nullopt;
  return OriginalImageSEHReplay{std::move(*Before), std::move(*After)};
}
} // namespace neverd::registration_state

namespace neverd {
using namespace registration_state;

namespace {
// Active analyzeCheckedX86SEHStates calls on this thread. Bound SEH calls are
// checked only by analyses nested less deeply than the limit.
thread_local unsigned SEHStateAnalysisDepth = 0;
} // namespace

unsigned x86SEHStateAnalysisLevel() {
  return std::min(SEHStateAnalysisDepth,
                  ::neverd::limits::ir::
                      kRegistrationConditionalCalleeMaxBoundCallCheckDepth);
}

namespace {
std::vector<const LowOp *> entryPrefixStdioCalls(const LowFunc &Function,
                                                 const std::set<va_t> &Targets,
                                                 size_t &Work);

RegistrationStateAnalysis solveCheckedX86SEHStates(
    const BinaryImage &Image, const LowFunc &Function,
    const std::vector<RegistrationCalleeStackContract> *Stacks,
    const std::vector<RegistrationLocalUnwindContract> *LocalUnwinds,
    const std::vector<RegistrationSEHControlContract> *Controls,
    RegistrationCallCalleeIndex *Index,
    const BoundCalleeProver *ScopedProver = nullptr,
    size_t *CumulativeWork = nullptr,
    SEHJumpRuntime::StdioReturnProver StdioReturn = {}) {
  unsigned &Depth = SEHStateAnalysisDepth;
  const bool CheckBoundCalls =
      Depth < ::neverd::limits::ir::
                  kRegistrationConditionalCalleeMaxBoundCallCheckDepth;
  ++Depth;
  auto RestoreDepth = llvm::scope_exit([&] { --Depth; });
  SEHJumpRuntime Jumps;
  Jumps.StdioReturn = std::move(StdioReturn);
  // Only immutable code and image contracts are shared for this solver.
  // Each invocation runs with its own frame, captures and live IAT bindings.
  BoundSEHGraphs Graphs;
  BoundCalleeProver Prove =
      [&](const LowOp &Op, const FrameState &State, size_t &Work,
          const std::map<int32_t, SEHJumpCapture> &Captures) {
        // General bound helpers still require complete value cells. The
        // runtime argument byte inventory supplies no helper-borrow authority.
        return proveBoundSEHCalleeInGraph(Image, Op, State, Work, &Captures,
                                          nullptr, &Jumps.ImportSlots, true,
                                          &Graphs);
      };
  SEHPrivateCallProof PrivateCalls(Image, Function);
  Jumps.OpaqueStack = [&](const LowOp &Op, size_t &Work) {
    return PrivateCalls.opaqueStackPop(Op, Work);
  };
  if (ScopedProver && !Image.DataAddressRelocOperands.empty())
    Jumps.DataAddressReturn = [&](const LowOp &Op, size_t &Work) {
      return checkedRegistrationDataAddressReturn(Image, Function, Op, Work);
    };
  if (CheckBoundCalls)
    Jumps.PrivateCall = [&](const LowOp &Op, size_t &Work) {
      return PrivateCalls.preservesFrame(Op, Work);
    };
  bool HasInterlocked = false, HasSleep = false, HasRaise = false;
  for (const auto &Imported : Image.Imports) {
    const bool Atomic = registration_abi::isCheckedRegistrationInterlockedSlot(
        Image, Imported.IATAddr);
    const bool Sleep = registration_abi::isCheckedRegistrationSleepSlot(
        Image, Imported.IATAddr);
    const bool Raise = registration_abi::isCheckedRegistrationRaiseSlot(
        Image, Imported.IATAddr);
    HasRaise |= Raise;
    HasInterlocked |= Atomic;
    HasSleep |= Sleep;
    if (checkedJumpRuntime(Image, Imported.IATAddr, true) ||
        isCheckedControlFPSlot(Image, Imported.IATAddr) ||
        registration_abi::isCheckedRegistrationStartupInfoSlot(
            Image, Imported.IATAddr) ||
        registration_abi::isCheckedRegistrationHeapTerminationSlot(
            Image, Imported.IATAddr) ||
        Atomic || Sleep || Raise)
      Jumps.ImportSlots.insert(Imported.IATAddr);
  }
  // A nested finally can use the same local-unwind slot as its caller. Its
  // authenticated veneer remains live across a disjoint IAT write, just like
  // the setjmp and RaiseException slots passed to the bound callee.
  if (LocalUnwinds)
    for (const auto &Unwind : *LocalUnwinds)
      if (Unwind.ImportSlot &&
          getCheckedX86LocalUnwindContract(Image, Unwind.Target,
                                           Unwind.Indirect) == Unwind)
        Jumps.ImportSlots.insert(Unwind.ImportSlot);
  Jumps.Capture = [&](const LowOp &Op, const FrameState &State, bool Installed,
                      size_t &Work) {
    return prepareSEHJumpCapture(Image, Function, Op, State, Installed, Work);
  };
  Jumps.Resume = [&](const LowOp &Op, size_t &Work) {
    const auto Binding = checkedJumpRuntimeCall(Image, Function, Op, Work);
    return Binding && Binding->Routine == JumpRuntimeBinding::Kind::Resume;
  };
  Jumps.Raise = [&](const LowOp &Op, const FrameState &State, size_t &Work) {
    return registration_abi::hasClosedRegistrationRaise(Image, Op, State) &&
           registration_abi::chargeCalleeWork(Work, 10);
  };
  if (HasRaise && CheckBoundCalls && !ScopedProver)
    Jumps.PlainRaise = [&](const LowOp &Op, va_t Slot, const FrameState &Frame,
                           const std::set<int32_t> &Initialized, size_t &Work,
                           ConditionalCallResult &Invocation) {
      if (!registration_abi::isCheckedRegistrationRaiseSlot(Image, Slot) ||
          !registration_abi::hasConditionalCallFrame(
              Image, Op, Frame, Work, &Initialized, nullptr, nullptr, nullptr,
              &Invocation) ||
          !Invocation.Dispatch || !Invocation.Dispatch->Raise)
        return false;
      return registration_abi::chargeCalleeWork(Work, 6) &&
             registration_abi::hasRegistrationRaiseOperand(
                 Image, Invocation.Dispatch->Raise->Address, Slot);
    };
  if (CheckBoundCalls)
    Jumps.PlainReadFault = [&](const LowOp &Op, const FrameState &Frame,
                               const std::set<int32_t> &Initialized,
                               size_t &Work) {
      return checkedPlainCallReadFault(Image, Function, Op, Frame, Initialized,
                                       Work);
    };
  Jumps.ControlFP = [&](const LowOp &Op, size_t &Work) {
    return isCheckedControlFPCall(Image, Op, Work);
  };
  Jumps.StartupInfo = [&](const LowOp &Op, size_t &Work) {
    return registration_abi::isCheckedRegistrationStartupInfoCall(Image, Op,
                                                                  Work);
  };
  Jumps.HeapTermination = [&](const LowOp &Op, size_t &Work) {
    return registration_abi::isCheckedRegistrationHeapTerminationCall(Image, Op,
                                                                      Work);
  };
  if (HasInterlocked)
    Jumps.Interlocked = [&](const LowOp &Op, size_t &Work) {
      return registration_abi::isCheckedRegistrationInterlockedCall(Image, Op,
                                                                    Work);
    };
  if (HasSleep)
    Jumps.Sleep = [&](const LowOp &Op, size_t &Work) {
      return registration_abi::isCheckedRegistrationSleepCall(Image, Op, Work);
    };
  Jumps.ImageMemory = [&](va_t Address, uint16_t Width, bool Write,
                          size_t &Work) {
    return registration_abi::hasSEHCallbackImageMemory(Image, Address, Width,
                                                       Write, Work);
  };
  // Start the process-specific proof only at the first reached, ordinary
  // formatter. Its receipt and physical call inventory belong to this solve.
  const LowOp *Anchor = nullptr;
  size_t Admission = 0;
  std::optional<ProcessImportEffects> Process;
  bool Tried = false;
  std::map<const LowOp *, bool> Matched;
  if (Index && !ScopedProver && Stacks && CheckBoundCalls && HasRaise &&
      Function.ExceptionMetadata &&
      Function.ExceptionMetadata->Personality ==
          ExceptionPersonality::ExceptHandler3) {
    std::set<va_t> Targets;
    for (const auto &Stack : *Stacks)
      if (isStdioForwardingCandidate(Image, Stack))
        Targets.insert(Stack.Target);
    const auto Prefix = entryPrefixStdioCalls(Function, Targets, Admission);
    if (!Prefix.empty())
      Anchor = Prefix.front();
  }
  std::optional<RegistrationSourceCallScope> SourceCalls;
  if (Anchor) {
    SourceCalls.emplace(Image, Function);
    Jumps.ProcessImports = [&](const LowOp &Op, const FrameState &Frame,
                               bool Ordinary, size_t &Used) {
      if (!registration_abi::chargeCalleeWork(Used, 1))
        return false;
      if (!Tried && Ordinary && &Op == Anchor) {
        Tried = true;
        const auto Args =
            PrivateCalls.stdioInvocation(Op, Frame, nullptr, Used);
        if (Args) {
          for (const auto &I : Image.Imports) {
            if (!registration_abi::chargeCalleeWork(Used, 1))
              return false;
            if (!registration_abi::isCheckedRegistrationRaiseSlot(Image,
                                                                  I.IATAddr))
              continue;
            std::optional<StdioProcessStart> Start;
            const auto Return = checkFirstStdioReturn(
                Image, Op.Addr, *Args, I.IATAddr, Used, nullptr, &Start);
            if (Return && Return->Address == Op.Addr + 5 && Start &&
                Start->Parent == Function.Entry)
              Process = checkPE32ProcessImportEffects(
                  Image, *Start, Op.Inputs[0].Offset, *Args, Used);
            break;
          }
        }
      }
      if (!Process || Op.NumInputs != 1 || !Op.Inputs[0].isConst() ||
          Op.Inputs[0].Size != 4)
        return false;
      const auto It = Process->Calls.find(Op.Addr);
      if (It == Process->Calls.end() || Op.Inputs[0].Offset != It->second)
        return false;
      auto [M, New] = Matched.try_emplace(&Op, false);
      if (New)
        M->second =
            checkedRegistrationDirectCall(Image, Function, Op, Used) != nullptr;
      return M->second;
    };
  }
  const auto Cookies =
      Function.ExceptionMetadata
          ? getSEHCookieInputs(Image, *Function.ExceptionMetadata)
          : SEHCookieInputs{};
  const SEH4EntryCalls Shared(Image, Function);
  if (CumulativeWork && !registration_abi::chargeCalleeWork(
                            *CumulativeWork, Shared.WorkUsed + Admission))
    return {};
  RegistrationStateSolver Solver(
      Function, Cookies.CookieVA, Cookies.CheckVA, nullptr, nullptr, Stacks,
      LocalUnwinds, Controls, nullptr,
      CheckBoundCalls ? (ScopedProver ? ScopedProver : &Prove) : nullptr,
      &Jumps, nullptr, nullptr, nullptr,
      Shared.Entry ? &*Shared.Entry : nullptr, &Shared.Exits);
  auto States = Solver.run(CumulativeWork ? *CumulativeWork : 0);
  if (CumulativeWork) {
    *CumulativeWork = Solver.workUsed();
    return States;
  }
  if (Index && (!Index->chargeStateWork(Shared.WorkUsed + Admission) ||
                !Index->chargeStateWork(Solver.workUsed()))) {
    States.Complete = States.CallbackStatesComplete =
        States.RegistrationLifetimeComplete = false;
    States.SEHInvocationExitsComplete = States.SEHExceptionAccessesComplete =
        false;
    States.SEHInvocationExits.clear();
    States.SEHJumpResumptionsComplete = false;
    States.SEHJumpResumptions.clear();
    States.SEHJumpCapturesComplete = false;
    States.SEHJumpCaptures.clear();
    States.SEHStateStoresComplete = false;
    States.SEHStateStores.clear();
    States.SEHBoundCallsComplete = false;
    States.SEHBoundCalls.clear();
    States.SEHExceptionAccesses.clear();
    States.Diagnostics.push_back("SEH callee state proof budget exhausted");
  }
  return States;
}

// Follow the parent's single-entry straight-line prefix. A later callback,
// loop or a second incoming edge cannot reuse a receipt from its first visit.
std::vector<const LowOp *> entryPrefixStdioCalls(const LowFunc &Function,
                                                 const std::set<va_t> &Targets,
                                                 size_t &Work) {
  std::vector<const LowOp *> Calls;
  if (Targets.empty())
    return Calls;
  const LowBlock *Block = nullptr;
  std::map<int, const LowBlock *> Blocks;
  for (const auto &B : Function.Blocks) {
    if (!registration_abi::chargeCalleeWork(Work, 1) ||
        !Blocks.emplace(B.Id, &B).second)
      return {};
    if (B.StartAddr == Function.Entry)
      Block = &B;
  }
  if (!Block || !Block->Preds.empty())
    return Calls;
  while (Block && Block->ExceptionalPreds.empty()) {
    for (const auto &Op : Block->Ops) {
      if (!registration_abi::chargeCalleeWork(Work, 1))
        return {};
      if (Op.Opcode == NdOp::CALL && Op.NumInputs == 1 &&
          Op.Inputs[0].isConst() && Targets.contains(Op.Inputs[0].Offset))
        Calls.push_back(&Op);
    }
    if (Block->Succs.size() != 1)
      break;
    const auto It = Blocks.find(Block->Succs.front());
    if (It == Blocks.end() || It->second->StartAddr != Block->EndAddr ||
        It->second->StartAddr <= Block->StartAddr ||
        It->second->Preds.size() != 1 || It->second->Preds.front() != Block->Id)
      break;
    Block = It->second;
  }
  return Calls;
}
} // namespace

RegistrationStateAnalysis analyzeCheckedX86SEHStates(
    const BinaryImage &Image, const LowFunc &Function,
    const std::vector<RegistrationCalleeStackContract> *Stacks,
    const std::vector<RegistrationLocalUnwindContract> *LocalUnwinds,
    const std::vector<RegistrationSEHControlContract> *Controls,
    RegistrationCallCalleeIndex *Index) {
  return solveCheckedX86SEHStates(Image, Function, Stacks, LocalUnwinds,
                                  Controls, Index);
}

OriginalImageSEHCallerProof registration_state::analyzeOriginalImageSEHCaller(
    const BinaryImage &Image, const LowFunc &Function, size_t &Work) {
  OriginalImageSEHCallerProof Result;
  if (!registration_abi::chargeCalleeWork(Work, 1) || Image.Arch != Arch::X86 ||
      Image.Format != BinaryFormat::COFF || Image.Bits != Bitness::Bits32 ||
      Image.IsRelocatable || !Function.hasCompleteLiftCoverage() ||
      !Function.ExceptionMetadata ||
      !Function.ExceptionMetadata->Registration ||
      Function.ExceptionMetadata->Cxx ||
      !registration_abi::chargeDecodedCallee(Work, Function))
    return Result;
  RegistrationCallCalleeIndex Index(Image, &Work);
  const auto Stacks = Index.stackContracts(Function);
  const auto Unwinds = Index.localUnwindContracts(Function);
  const auto Controls = Index.sehControlContracts(Function);
  if (!Stacks || !Unwinds || !Controls)
    return Result;
  SEHPrivateCallProof Stdio(Image, Function);
  std::set<va_t> StdioTargets;
  for (const auto &Stack : *Stacks) {
    if (!registration_abi::chargeCalleeWork(Work, 1))
      return Result;
    if (isStdioForwardingCandidate(Image, Stack))
      StdioTargets.insert(Stack.Target);
  }
  bool Complete = true;
  const auto PrefixCalls = entryPrefixStdioCalls(Function, StdioTargets, Work);
  bool CheckedStdioReturn = false;
  SEHJumpRuntime::StdioReturnProver StdioReturn =
      [&](const LowOp &Op, va_t ReturnPC, const FrameState &Parent,
          size_t &Used) {
        if (!registration_abi::chargeCalleeWork(Used, PrefixCalls.size() + 1) ||
            !llvm::is_contained(PrefixCalls, &Op))
          return false;
        const auto Args = Stdio.stdioInvocation(Op, Parent, nullptr, Used);
        const auto Seen = Result.Stdio.find({Op.Addr, Op.Seq});
        if (!Args || Seen == Result.Stdio.end() || Seen->second != Args)
          return false;
        if (&Op != PrefixCalls.front()) {
          if (!Result.StdioPrefix)
            return false;
          const auto It = Result.StdioPrefix->Calls.find(Op.Addr);
          return It != Result.StdioPrefix->Calls.end() &&
                 It->second == StartupStdioOccurrence{*Args, ReturnPC};
        }
        if (!CheckedStdioReturn) {
          CheckedStdioReturn = true;
          for (const auto &Imported : Image.Imports) {
            if (!registration_abi::chargeCalleeWork(Used, 1))
              break;
            if (registration_abi::isCheckedRegistrationRaiseSlot(
                    Image, Imported.IATAddr)) {
              Result.FirstStdioReturn =
                  checkFirstStdioReturn(Image, Op.Addr, *Args, Imported.IATAddr,
                                        Used, &Result.StdioPrefix);
              break;
            }
          }
        }
        return Result.FirstStdioReturn &&
               Result.FirstStdioReturn->Address == ReturnPC;
      };
  std::set<std::pair<va_t, int>> OrdinaryInvocations;
  BoundCalleeProver Prove =
      [&](const LowOp &Op, const FrameState &Parent, size_t &Used,
          const std::map<int32_t, SEHJumpCapture> &Captures)
      -> std::optional<BoundCalleeEffect> {
    if (!registration_abi::chargeCalleeWork(
            Used, Result.Invocations.size() + OrdinaryInvocations.size() + 1))
      return std::nullopt;
    const auto Key = std::make_pair(Op.Addr, Op.Seq);
    if (Op.NumInputs == 1 && Op.Inputs[0].isConst() &&
        StdioTargets.contains(Op.Inputs[0].Offset)) {
      const auto Args = Stdio.stdioInvocation(Op, Parent, nullptr, Used);
      auto [It, New] = Result.Stdio.try_emplace(Key, Args);
      if (!New && It->second != Args)
        It->second.reset();
    }
    auto Found = Result.Invocations.find(Key);
    if (Found != Result.Invocations.end()) {
      const auto &Proof = Found->second;
      if (Op.NumInputs != 1 || !Op.Inputs[0].isConst() ||
          Op.Inputs[0].Offset != Proof.Call.TargetVA ||
          Parent.Registers[x86reg::RSP / x86reg::GeneralRegStride].Offset !=
              Proof.Call.StackOffset) {
        Complete = false;
        return std::nullopt;
      }
      for (const auto &[Offset, Expected] : Proof.Arguments) {
        const auto Actual = registration_abi::readCallerFrameWord(
            Parent, Offset, nullptr, Used);
        if (!Actual || *Actual != Expected) {
          Complete = false;
          return std::nullopt;
        }
      }
    } else {
      auto Proof =
          proveBoundOriginalImageSEHCallee(Image, Op, Parent, Used, nullptr);
      if (!Proof) {
        if (OrdinaryInvocations.size() >= limits::kMaxRegistrationEHRecords) {
          Complete = false;
          return std::nullopt;
        }
        OrdinaryInvocations.insert(Key);
        return proveBoundSEHCallee(Image, Op, Parent, Used, &Captures);
      }
      // A prior ordinary invocation may have different or unknown inputs.
      // A later exact query cannot remove that earlier occurrence from the
      // recipe merely because both paths preserve the same private frame.
      if (OrdinaryInvocations.count(Key))
        Complete = false;
      if (Result.Invocations.size() >= limits::kMaxRegistrationEHRecords) {
        Complete = false;
        return std::nullopt;
      }
      Found = Result.Invocations.emplace(Key, std::move(*Proof)).first;
    }
    BoundCalleeEffect Effect;
    const auto &Scalar = Found->second.ReturnValue;
    if (const auto *Full = std::get_if<uint32_t>(&Scalar))
      Effect.ReturnValue = FrameValue::constant(*Full);
    else {
      FrameValue Returned;
      Returned.PartialLowByte = std::get<uint8_t>(Scalar);
      Effect.ReturnValue = projectX86CallReturnValue(Returned);
    }
    Effect.NativeCall = Found->second.Call;
    return Effect;
  };
  Result.States =
      solveCheckedX86SEHStates(Image, Function, &*Stacks, &*Unwinds, &*Controls,
                               nullptr, &Prove, &Work, std::move(StdioReturn));
  Result.InvocationsComplete = Complete && Result.States.Complete &&
                               Result.States.CallbackStatesComplete &&
                               Result.States.RegistrationLifetimeComplete &&
                               Result.States.ChainOperationsComplete &&
                               Result.States.SEHBoundCallsComplete &&
                               (Function.ExceptionMetadata->Personality !=
                                    ExceptionPersonality::ExceptHandler4 ||
                                Result.States.SecurityCookiesComplete);
  for (const auto &[Key, Invocation] : Result.Invocations) {
    if (!registration_abi::chargeCalleeWork(
            Work, Result.States.SEHBoundCalls.size() + 1) ||
        !llvm::is_contained(Result.States.SEHBoundCalls, Invocation.Call))
      Result.InvocationsComplete = false;
  }
  return Result;
}

bool RegistrationCallCalleeIndex::chargeStateWork(size_t Amount) {
  return registration_abi::chargeCalleeWork(Work, Amount);
}

} // namespace neverd
