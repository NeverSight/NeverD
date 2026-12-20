//===- HighCGoSupport.cpp - Go routines of the C support library ----------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// A Go function's C states what the Go runtime does for it through the Go
/// routines of NeverD's C support library (resources/c-support/neverd_go.h):
/// the closure context Go's internal ABI passes in a register of its own,
/// which translated C keeps in the goroutine's state, and the defer, panic
/// and recover flow goSourceFlow decides for both C views. Each call of a
/// runtime entry the table names (GoRuntimeEntries.h) calls its routine
/// instead; a function that defers starts an activation on entry, whose own
/// setjmp returns again after a recovery and then jumps to the function's
/// deferreturn path, and which ends as the function returns; a function that
/// calls recover() claims, on entry, the deferred call it is, and a compiler
/// wrapper hands the claim on to the function it calls. A static closure's
/// word is a word of the unit holding the translated function. LLVM C does
/// the same on its source clone (emitSourceGo).
///
/// A unit of one such function reads the image's data where the image holds
/// it, the original loaded image storage LLVM C's units read too: Go's
/// runtime compares type descriptors, interface tables and closures by
/// address, and the image's data holds absolute addresses into itself, so a
/// copy a unit of one function defined would be another object, and two
/// units would define it twice.
//===----------------------------------------------------------------------===//

#include "HighCWriter.h"

#include "neverd/backend/GoSupportRoutines.h"
#include "neverd/ir/intrinsics/Intrinsics.h"
#include "neverd/ir/low/GoCallContract.h"
#include "neverd/loader/SymbolDecoration.h"

#include "llvm/ADT/ScopeExit.h"
#include "llvm/ADT/StringExtras.h"
#include "llvm/Support/ErrorHandling.h"

#include <functional>
#include <stdexcept>

using namespace neverd;

namespace {

/// The Go routines a function's C calls.
struct GoRoutinesCalled {
  bool GetContext = false;
  bool SetContext = false;
};

GoRoutinesCalled goRoutinesCalled(const HighFunc &Func) {
  GoRoutinesCalled Called;
  std::function<void(const HighExpr &)> Visit = [&](const HighExpr &E) {
    Called.GetContext |= E.IntrinsicId == Intrinsic::GoClosureContext;
    Called.SetContext |= E.IntrinsicId == Intrinsic::GoSetClosureContext;
    for (const ExprPtr &Operand : E.Operands)
      if (Operand)
        Visit(*Operand);
    if (E.IndirectTarget)
      Visit(*E.IndirectTarget);
  };
  walkStmts(Func.Body, [&](const HighStmt &S) {
    forEachExpr(S, [&](const ExprPtr &Root) {
      if (Root)
        Visit(*Root);
    });
  });
  return Called;
}

std::string hex(va_t Address) { return "0x" + llvm::utohexstr(Address); }

[[noreturn]] void refuse(const std::string &Why) {
  throw std::invalid_argument("Go defer, panic and recover have no C form: " +
                              Why);
}

std::string goFrameAddress(std::optional<uint64_t> FrameBaseOffset,
                           int64_t EntryOffset) {
  if (!FrameBaseOffset)
    refuse("its deferred calls have no frame storage");
  const int64_t Offset = static_cast<int64_t>(*FrameBaseOffset) + EntryOffset;
  if (Offset < 0)
    refuse("its deferred calls lie outside its frame");
  return "(uint8_t *)&" + kFrameStorageName.str() + " + " +
         std::to_string(Offset);
}

/// The names the lowering gives the activation and the claim.
constexpr const char *Activation = "neverd_go_activation";
constexpr const char *Eligible = "neverd_go_eligible";
constexpr const char *OpenSlotList = "neverd_go_slots";

/// The id of the variable a routine's value prints as (SubstitutedVarNames).
constexpr int RoutineValueVarId = -2000;

/// Whether the routine for \p Call returns a value: a recovered value's type
/// word, or an allocation.
bool routineReturnsValue(GoSupportCall Call) {
  return Call == GoSupportCall::Recover || Call == GoSupportCall::NewObject ||
         Call == GoSupportCall::Malloc;
}

} // namespace

bool HighCWriter::statesGoRuntime() const {
  if (!Opts.Image || Opts.StructuredExceptionSyntax ||
      (Opts.TheArch != Arch::X64 && Opts.TheArch != Arch::AArch64))
    return false;
  const auto &Module = Opts.Image->ExceptionMetadata.GoModule;
  return Module && (Module->RegisterArguments || Module->StackArguments);
}

bool HighCWriter::readsRustOriginalImageStorage() const {
  return Opts.Image && !Opts.StructuredExceptionSyntax &&
         Opts.LinkDefinitionsByImageSymbol && !Opts.WholeProgram &&
         !Opts.Image->IsRelocatable &&
         (Opts.Format == BinaryFormat::MachO ||
          Opts.Format == BinaryFormat::COFF) &&
         (Opts.TheArch == Arch::X64 || Opts.TheArch == Arch::AArch64) &&
         !Opts.Image->isArm64e() &&
         Opts.Image->ExceptionMetadata.Runtime.Runtime ==
             SourceLanguageRuntime::Rust;
}

bool HighCWriter::readsOriginalImageStorage() const {
  return readsRustOriginalImageStorage() ||
         (statesGoRuntime() && !Opts.WholeProgram &&
          !Opts.Image->IsRelocatable);
}

void HighCWriter::addOriginalImageStorage() {
  OriginalImageStorage.reset();
  if (!readsOriginalImageStorage())
    return;
  const auto InvalidStorage = [&] {
    if (readsRustOriginalImageStorage())
      throw std::invalid_argument(
          "Rust original image storage has invalid bounds");
  };
  // One span over every segment, as LLVM C's storage (originalImageStorage):
  // a linked image keeps the distances between its regions.
  va_t Begin = InvalidVA, End = 0;
  for (const Segment &Seg : Opts.Image->Segments) {
    const uint64_t Size = Seg.Size ? Seg.Size : Seg.Data.size();
    // A region the program cannot touch holds nothing it reads, as Mach-O's
    // __PAGEZERO.
    if (!Size ||
        (!Seg.isReadable() && !Seg.isWritable() && !Seg.isExecutable()))
      continue;
    if (Size > InvalidVA - Seg.VA)
      return InvalidStorage();
    Begin = std::min(Begin, Seg.VA);
    End = std::max(End, Seg.VA + Size);
  }
  if (Begin >= End)
    return InvalidStorage();
  OriginalImageStorage =
      OriginalImage{Begin, End,
                    GlobalIdentifierAllocator.allocate(
                        "unk_" + llvm::utohexstr(Begin), "unk")};
  // The unit defines none of the image's bytes: the objects a C library
  // header declares, and those another module or the linker defines, stay
  // what they are.
  std::erase_if(ImageBackings, [](const ImageBacking &Backing) {
    return !Backing.Header && !Backing.External;
  });
}

void HighCWriter::collectGoStaticClosures(const std::vector<HighFunc> &Funcs) {
  GoStaticClosures.clear();
  if (!statesGoRuntime())
    return;
  const uint16_t PointerBytes = getTargetRegInfo(Opts.TheArch).PointerSize;
  HighExprSet Seen;
  std::function<void(const ExprPtr &)> Visit = [&](const ExprPtr &E) {
    if (!E || !Seen.insert(E.get()).second)
      return;
    for (const ExprPtr &Operand : E->Operands)
      Visit(Operand);
    Visit(E->IndirectTarget);
    // A number the machine computes with names no closure.
    if (E->Kind != ExprKind::Const ||
        E->ConstProvenance == ConstantAddressProvenance::Scalar ||
        E->ConstProvenance == ConstantAddressProvenance::AddressFragment ||
        (E->Type && E->Type->Size != PointerBytes) ||
        GoStaticClosures.count(E->ConstVal))
      return;
    const std::optional<va_t> Function =
        goStaticClosureFunction(*Opts.Image, E->ConstVal);
    if (!Function)
      return;
    noteFunctionAddress(*Function, Funcs, /*ProvenCodeAddress=*/true);
    if (!FunctionAddressNames.count(*Function))
      return;
    GoStaticClosures.emplace(
        E->ConstVal,
        GoStaticClosure{*Function,
                        GlobalIdentifierAllocator.allocate(
                            "neverd_go_funcval_" + llvm::utohexstr(E->ConstVal),
                            "neverd_go_funcval"),
                        {}});
  };
  for (const HighFunc &Func : Funcs)
    walkStmts(Func.Body, [&](const HighStmt &S) { forEachExpr(S, Visit); });
}

void HighCWriter::writeGoStaticClosures(const std::vector<HighFunc> &Funcs) {
  // Declaration allocation decides whether the target is callable or only
  // an address alias. The latter is never a prototype for an indirect call.
  for (const HighFunc &Func : Funcs) {
    if (!lowersGoExceptions(Func))
      continue;
    const auto Bind = [&](const GoSavedCall &Call) {
      const auto It = GoStaticClosures.find(Call.Closure);
      if (It == GoStaticClosures.end() || It->second.Function != Call.Entry) {
        GoRefusals.emplace(&Func, "Go defer, panic and recover have no C form: "
                                  "a deferred function value has no C binding");
        return;
      }
      auto &Closure = It->second;
      const auto &Target = FunctionAddressNames.at(Closure.Function);
      const auto *Def = Target.Definition;
      if ((!Def && FunctionAddressAliases.count(Target.Symbol)) ||
          (Def &&
           (Def->IsVariadic || Def->Params.size() != Call.Arguments.size() ||
            llvm::any_of(Def->Params, [](const HighParam &P) {
              return !P.Type || P.Type->Size != sizeof(uint64_t) ||
                     (P.Type->Kind != NdTypeKind::Int &&
                      P.Type->Kind != NdTypeKind::Ptr);
            })))) {
        GoRefusals.emplace(&Func,
                           "Go defer, panic and recover have no C form: "
                           "a deferred function has no matching C signature");
        return;
      }
      if (Closure.Adapter.empty()) {
        Closure.Adapter = GlobalIdentifierAllocator.allocate(
            "neverd_go_invoke_" + llvm::utohexstr(Call.Closure),
            "neverd_go_invoke");
        Closure.Words = static_cast<unsigned>(Call.Arguments.size());
      }
    };
    for (const auto &Call : Func.GoSource->SavedCalls)
      Bind(Call);
    for (const auto &[Address, Registration] : Func.GoSource->RegisteredCalls)
      Bind(Registration.Saved);
  }
  for (const auto &[Address, Closure] : GoStaticClosures) {
    if (Opts.EmitComments)
      OS << "/* neverd.go.closure: " << hex(Address)
         << " holds the translated function */\n";
    const auto &Target = FunctionAddressNames.at(Closure.Function);
    const auto Name = functionAddressIdentifier(Target);
    OS << "static void *const " << Closure.Name << " = (void *)" << Name
       << ";\n";
    if (Closure.Adapter.empty())
      continue;
    OS << "static void " << Closure.Adapter
       << "(uint64_t first, uint64_t second) {\n";
    if (!Closure.Words)
      OS << "    (void)first;\n";
    if (Closure.Words < GoSavedCall::MaxWords)
      OS << "    (void)second;\n";
    OS << "    " << Name << "(";
    for (unsigned I = 0; I < Closure.Words; ++I) {
      if (I)
        OS << ", ";
      if (Target.Definition &&
          Target.Definition->Params[I].Type->Kind == NdTypeKind::Ptr)
        OS << "(void *)(uintptr_t)";
      OS << (I ? "second" : "first");
    }
    OS << ");\n}\n";
  }
}

bool HighCWriter::lowersGoExceptions(const HighFunc &Func) const {
  return EmitFunctionWrapper && statesGoRuntime() && Func.GoSource &&
         Func.GoSource->Refusal.empty() && !GoRefusals.count(&Func);
}

void HighCWriter::collectGoExceptionReferences(
    const std::vector<HighFunc> &Funcs) {
  GoRefusals.clear();
  if (!Opts.Image || Opts.StructuredExceptionSyntax)
    return;
  // A flow with no C form keeps its readable form, saying why
  // (writeAnalysisOnlyFunction), on a target the support library states no
  // Go runtime for too (goSourceFlow).
  const bool States = statesGoRuntime();
  for (const HighFunc &Func : Funcs) {
    if (!Func.GoSource)
      continue;
    if (!Func.GoSource->Refusal.empty()) {
      GoRefusals.emplace(&Func, Func.GoSource->Refusal);
      continue;
    }
    if (!States)
      continue;
    try {
      (void)planGoLowering(Func);
    } catch (const std::invalid_argument &Refusal) {
      GoRefusals.emplace(&Func, Refusal.what());
    }
  }
}

HighCWriter::GoLowering
HighCWriter::planGoLowering(const HighFunc &Func) const {
  const GoSourceFlow &Flow = *Func.GoSource;
  GoLowering Plan;
  // The runtime entry the image's symbol at a call's target names.
  auto EntryCalled = [&](const HighExpr &Call) -> std::optional<GoSupportCall> {
    if (Call.IsIndirectCall || !Call.CallAddr || Call.CallAddr == InvalidVA)
      return std::nullopt;
    const Symbol *Named = imageSymbolAt(Call.CallAddr);
    return Named ? goSupportCallFor(cNameOfSymbol(
                       Named->Name, Opts.Image->Format, Opts.Image->Arch))
                 : std::nullopt;
  };
  // A call the machine code makes, which has a call site: no intrinsic, nor
  // the read of the return address C names as __builtin_return_address, as
  // runtime.deferreturn's getcallerpc, a wrapper only in the traceback's
  // FuncID, reads it. The LLVM route sees no call there either.
  const auto MachineCall = [](const HighExpr &E) {
    return E.Kind == ExprKind::Call && E.IntrinsicId == Intrinsic::None &&
           E.CallSiteAddr;
  };
  // A stack-ABI registration returns a status, often tested inside a
  // branch. It reads the proven stores instead of evaluating the same
  // words twice. Discard no effects folded into those operands.
  const bool Stack = Opts.Image->ExceptionMetadata.GoModule->StackArguments;
  std::set<va_t> Registered;
  const auto CheckOperand = [&](const auto &Self, const ExprPtr &E) -> void {
    if (!E)
      return;
    if (E->Kind == ExprKind::Call || E->Kind == ExprKind::Store ||
        E->MemoryOrdering != NdMemoryOrdering::None ||
        E->MemoryAddressSpace != NdMemoryAddressSpace::Default)
      refuse("a deferred call's registration has an effectful operand");
    E->forEachChildExpr([&](const ExprPtr &Child) { Self(Self, Child); });
  };
  // Other calls of runtime entries and calls a wrapper makes must be
  // the value of their own statement, which writeGoStatement prints.
  std::function<void(const HighExpr &, const HighExpr *)> Nested =
      [&](const HighExpr &E, const HighExpr *Statement) {
        if (MachineCall(E)) {
          const auto It = Flow.RegisteredCalls.find(E.CallSiteAddr);
          if (It != Flow.RegisteredCalls.end()) {
            const auto Kind = EntryCalled(E);
            if (!Kind || Flow.Calls.at(E.CallSiteAddr) != *Kind ||
                !goSupportCallPasses(*Kind, E.Operands.size(), Stack,
                                     It->second.Saved.Arguments.size()))
              refuse("the registration at " + hex(E.CallSiteAddr) +
                     " has no matching C call");
            E.forEachChildExpr([&](const ExprPtr &Child) {
              CheckOperand(CheckOperand, Child);
            });
            Registered.insert(E.CallSiteAddr);
            return;
          }
        }
        if (&E != Statement && E.Kind == ExprKind::Call &&
            E.IntrinsicId == Intrinsic::None &&
            ((E.CallSiteAddr && Flow.Calls.count(E.CallSiteAddr)) ||
             EntryCalled(E) || (Flow.Wrapper && MachineCall(E))))
          refuse("the call at " + hex(E.CallSiteAddr) +
                 " is part of an expression");
        E.forEachChildExpr([&](const ExprPtr &Child) {
          if (Child)
            Nested(*Child, Statement);
        });
      };
  // A call HighIR copied, as into each arm a small tail ends, is lowered in
  // each copy: each runs on its own path.
  walkStmts(Func.Body, [&](const HighStmt &S) {
    const HighExpr *Call = itaniumStatementCall(S);
    if (Call && Call->IntrinsicId != Intrinsic::None)
      Call = nullptr;
    forEachExpr(S, [&](const ExprPtr &E) {
      if (E)
        Nested(*E, Call);
    });
    if (!Call || Flow.RegisteredCalls.count(Call->CallSiteAddr))
      return;
    const auto Listed = Call->CallSiteAddr ? Flow.Calls.find(Call->CallSiteAddr)
                                           : Flow.Calls.end();
    if (Listed == Flow.Calls.end()) {
      if (EntryCalled(*Call))
        refuse("the call at " + hex(Call->CallSiteAddr) +
               " names a runtime entry its MedIR calls nowhere");
      if (Flow.Wrapper && MachineCall(*Call))
        Plan.Wrapped.insert(&S);
      return;
    }
    if (!goSupportCallPasses(Listed->second,
                             static_cast<unsigned>(Call->Operands.size()),
                             Stack))
      refuse("the call at " + hex(Call->CallSiteAddr) + " passes " +
             std::to_string(Call->Operands.size()) + " arguments");
    if (!routineReturnsValue(Listed->second) && S.Kind == StmtKind::Return &&
        S.RetVal)
      refuse("the call at " + hex(Call->CallSiteAddr) + " is a returned value");
    if (!goKeepsRuntimeCall(Listed->second, Stack))
      Plan.Calls.emplace(&S, Listed->second);
  });
  if (Registered.size() != Flow.RegisteredCalls.size())
    refuse("a deferred call's registration has no C call site");
  if (!Flow.Defers)
    return Plan;

  // A recovery jumps to the deferreturn path, which runs straight on to a
  // return: what it reads of the body's values, goSourceFlow found the
  // frame's addresses, which prepareGoFrame finds printed so.
  std::function<bool(const std::vector<HighStmt> &)> Find =
      [&](const std::vector<HighStmt> &Stmts) {
        for (size_t I = 0; I < Stmts.size(); ++I) {
          if (Stmts[I].Addr == Flow.DeferReturn) {
            Plan.Path = &Stmts;
            Plan.PathAt = I;
            return true;
          }
          for (const std::vector<HighStmt> *List :
               {&Stmts[I].Body, &Stmts[I].ElseBody, &Stmts[I].DefaultBody})
            if (Find(*List))
              return true;
          for (const SwitchCase &Case : Stmts[I].Cases)
            if (Find(Case.Body))
              return true;
        }
        return false;
      };
  if (!Find(Func.Body))
    refuse("its deferreturn path at " + hex(Flow.DeferReturn) +
           " prints no statement");
  bool Returns = false;
  for (size_t I = Plan.PathAt; I < Plan.Path->size() && !Returns; ++I) {
    const HighStmt &S = (*Plan.Path)[I];
    switch (S.Kind) {
    case StmtKind::Assign:
    case StmtKind::Call:
    case StmtKind::ExprStmt:
    case StmtKind::Store:
    case StmtKind::Nop:
      break;
    case StmtKind::Block:
      if (!S.Body.empty())
        refuse("its deferreturn path at " + hex(Flow.DeferReturn) +
               " runs no straight line to a return");
      break;
    case StmtKind::Return:
      Returns = true;
      break;
    default:
      refuse("its deferreturn path at " + hex(Flow.DeferReturn) +
             " runs no straight line to a return");
    }
  }
  if (!Returns)
    refuse("its deferreturn path at " + hex(Flow.DeferReturn) +
           " runs no straight line to a return");
  // The activation addresses the frame, as the original's deferreturn reads
  // it: the open-coded calls' bits and closures lie in it.
  if (Flow.OpenBits && Func.FrameSize <= 0)
    refuse("its open-coded deferred calls lie in no frame");
  return Plan;
}

void HighCWriter::prepareGoFrame(const HighFunc &Func,
                                 std::optional<uint64_t> FrameBaseOffset) {
  if (!GoLowered || !GoLowered->Path)
    return;
  const auto At = [&](int64_t EntryOffset) {
    return goFrameAddress(FrameBaseOffset, EntryOffset);
  };
  for (const auto &[Address, Registration] : Func.GoSource->RegisteredCalls) {
    const auto &Call = Registration.Saved;
    const auto &Closure = GoStaticClosures.at(Call.Closure);
    auto &Text = GoLowered->Registrations[Address];
    Text = std::string("neverd_go_deferproc_words(") + Activation + ", " +
           At(Registration.SizeSlot) + ", " + At(Registration.ClosureSlot) +
           ", &" + Closure.Name + ", " + Closure.Adapter;
    for (unsigned I = 0; I < GoSavedCall::MaxWords; ++I)
      Text += ", " + (I < Call.Arguments.size() ? At(Call.Arguments[I]) : "0");
    Text += ")";
  }
  const va_t Resume = Func.GoSource->DeferReturn;
  // What the path computes itself, and the parameters the body never
  // assigns, hold what they held before the setjmp.
  std::set<std::string> Assigned, Defined;
  walkStmts(Func.Body, [&](const HighStmt &S) {
    if (S.Kind == StmtKind::Assign && S.Dst &&
        (S.Dst->Kind == ExprKind::Var || S.Dst->Kind == ExprKind::Phi))
      Assigned.insert(varName(S.Dst->Var));
  });
  std::function<void(const HighExpr &)> Reads = [&](const HighExpr &E) {
    // An address of the frame prints as one in its storage.
    if (certifiedFrameStorageDisplacement(E))
      return;
    if (E.Kind == ExprKind::Var || E.Kind == ExprKind::Phi) {
      const std::string Name = varName(E.Var);
      if (!Defined.count(Name) &&
          (E.Var.Kind != MedVar::Param || Assigned.count(Name)))
        refuse("its deferreturn path at " + hex(Resume) + " reads " + Name +
               ", which only its body computes");
    }
    E.forEachChildExpr([&](const ExprPtr &Child) {
      if (Child)
        Reads(*Child);
    });
  };
  const std::vector<HighStmt> &Path = *GoLowered->Path;
  for (size_t I = GoLowered->PathAt; I < Path.size(); ++I) {
    const HighStmt &S = Path[I];
    forEachRhsExpr(S, [&](const ExprPtr &E) {
      if (E)
        Reads(*E);
    });
    if (S.Kind == StmtKind::Assign && S.Dst && S.Dst->Kind != ExprKind::Var &&
        S.Dst->Kind != ExprKind::Phi)
      Reads(*S.Dst);
    if (S.StoreAddr)
      Reads(*S.StoreAddr);
    if (S.Kind == StmtKind::Assign && S.Dst &&
        (S.Dst->Kind == ExprKind::Var || S.Dst->Kind == ExprKind::Phi))
      Defined.insert(varName(S.Dst->Var));
    if (S.Kind == StmtKind::Return)
      break;
  }
}

void HighCWriter::writeGoEntry(const HighFunc &Func,
                               std::optional<uint64_t> FrameBaseOffset) {
  if (!GoLowered)
    return;
  const GoSourceFlow &Flow = *Func.GoSource;
  const std::string Self = "(const void *)&" + functionIdentifier(Func);
  if (Flow.Recovers) {
    emitIndent(1);
    OS << "int " << Eligible << " = neverd_go_claim(" << Self << ");\n";
  }
  if (!Flow.Defers)
    return;
  const bool Storage = FrameBaseOffset.has_value();
  const auto At = [&](int64_t EntryOffset) {
    return goFrameAddress(FrameBaseOffset, EntryOffset);
  };
  std::string Locals = "0", Bits = "0", Slots = "0";
  if (Storage)
    Locals = "(void *)&" + kFrameStorageName.str();
  if (Flow.OpenBits && (Flow.OpenSlots || !Flow.OpenSlotList.empty())) {
    if (!Storage)
      refuse("its open-coded deferred calls lie in no frame");
    Bits = "(volatile uint8_t *)(" + At(*Flow.OpenBits) + ")";
  }
  if (Flow.OpenBits && Flow.OpenSlots)
    Slots = "(void *const volatile *)(" + At(*Flow.OpenSlots) + ")";
  // Slots apart are each bit's own, in an array that lives as long as the
  // frame.
  if (Flow.OpenBits && !Flow.OpenSlotList.empty()) {
    std::string List;
    for (const int64_t Slot : Flow.OpenSlotList)
      List += (List.empty() ? "" : ", ") +
              std::string("(void *const volatile *)(") + At(Slot) + ")";
    emitIndent(1);
    OS << "void *const volatile *const " << OpenSlotList << "[] = {" << List
       << "};\n";
    Slots = OpenSlotList;
  }
  // The activation ends as the function returns, by whichever return.
  emitIndent(1);
  OS << "neverd_go_frame *" << Activation
     << " __attribute__((cleanup(neverd_go_end))) = "
     << (Flow.OpenSlotList.empty() ? "neverd_go_enter("
                                   : "neverd_go_enter_slots(")
     << Locals << ", " << Bits << ", " << Slots << ");\n";
  for (size_t K = 0; K < Flow.SavedCalls.size(); ++K) {
    const auto &Call = Flow.SavedCalls[K];
    const auto &Closure = GoStaticClosures.at(Call.Closure);
    emitIndent(1);
    OS << "neverd_go_bind_defer(" << Activation << ", " << K << ", &"
       << Closure.Name << ", " << Closure.Adapter;
    for (unsigned I = 0; I < GoSavedCall::MaxWords; ++I)
      OS << ", " << (I < Call.Arguments.size() ? At(Call.Arguments[I]) : "0");
    OS << ");\n";
  }
  // _setjmp keeps no signal mask, which the support library's _longjmp
  // restores none of; Windows's setjmp passes the frame its longjmp unwinds
  // to, as MinGW's two-argument _setjmp takes it.
  emitIndent(1);
  OS << "if (" << (Opts.Format == BinaryFormat::COFF ? "setjmp" : "_setjmp")
     << "(*neverd_go_resume(" << Activation << ")))\n";
  emitIndent(2);
  OS << "goto L_" << llvm::utohexstr(Flow.DeferReturn) << ";\n";
}

bool HighCWriter::writeGoStatement(const HighStmt &Stmt, int Indent) {
  const auto Lowered = GoLowered->Calls.find(&Stmt);
  if (Lowered == GoLowered->Calls.end()) {
    // A wrapper of a deferred call hands its claim to the function it calls.
    if (GoLowered->Wrapped.count(&Stmt)) {
      const HighExpr &Call = *itaniumStatementCall(Stmt);
      emitIndent(Indent);
      OS << "neverd_go_wrap((const void *)&" << functionIdentifier(*CurrentFunc)
         << ", ";
      if (Call.IsIndirectCall && Call.IndirectTarget)
        OS << "(const void *)(uintptr_t)"
           << castOperandText(exprStr(*Call.IndirectTarget));
      else
        OS << "(const void *)&" << callIdentifier(Call);
      OS << ");\n";
    }
    return false;
  }
  const GoSupportCall Kind = Lowered->second;
  const HighExpr &Call = *itaniumStatementCall(Stmt);
  const auto Pointer = [&](size_t I) {
    return "(const void *)(uintptr_t)" +
           castOperandText(exprStr(*Call.Operands[I]));
  };
  const auto Word = [&](size_t I) {
    return "(uintptr_t)" + castOperandText(exprStr(*Call.Operands[I]));
  };
  std::string Text = goSupportRoutine(Kind, Opts.Image);
  switch (Kind) {
  case GoSupportCall::DeferConvert:
    llvm_unreachable("record conversion is never a support call");
  case GoSupportCall::Panic:
    Text += "(" + Pointer(0) + ", " + Pointer(1) + ")";
    break;
  case GoSupportCall::Recover:
    Text += std::string("(") + Eligible + ", 0)";
    break;
  case GoSupportCall::DeferProc:
    Text += std::string("(") + Activation + ", (void *)" + Word(0) + ")";
    break;
  case GoSupportCall::DeferProcStack:
    // The function value the record holds (GoDeferFunctionOffset).
    Text += std::string("(") + Activation +
            ", *(void *const *)((const uint8_t *)" + Pointer(0) + " + " +
            std::to_string(GoDeferFunctionOffset) + "))";
    break;
  case GoSupportCall::DeferReturn:
    Text += std::string("(") + Activation + ")";
    break;
  case GoSupportCall::Goexit:
  case GoSupportCall::WriteBarrier:
    Text += "()";
    break;
  case GoSupportCall::Throw:
    Text += "((const char *)" + Pointer(0) + ", " + Word(1) + ")";
    break;
  case GoSupportCall::NewObject:
    Text += "(" + Pointer(0) + ")";
    break;
  case GoSupportCall::Malloc:
    Text += "(" + Word(0) + ", " + Pointer(1) + ", (int)" +
            castOperandText(exprStr(*Call.Operands[2])) + ")";
    break;
  }
  // recover() returns an interface in two registers or two stack slots.
  // When the IR keeps both words, the routine's out-parameter supplies
  // the data word in the second slot of the destination.
  const uint16_t PointerBytes = getTargetRegInfo(Opts.TheArch).PointerSize;
  if (Kind == GoSupportCall::Recover && Stmt.Kind == StmtKind::Assign &&
      Stmt.Dst && Stmt.Dst->Type && Stmt.Dst->Type->Size == 2 * PointerBytes &&
      (Stmt.Dst->Kind == ExprKind::Var || Stmt.Dst->Kind == ExprKind::Phi)) {
    const std::string Dest = varName(Stmt.Dst->Var);
    const bool Declared =
        !Analysis.OmittedCallResults.count(&Stmt) &&
        (isEmittedParamName(Dest) || DeclaredCNames.count(Dest) ||
         DeclaredCNames.count(printedForwardedVar(Dest, 0)));
    if (!Declared) {
      emitIndent(Indent);
      OS << Text << ";\n";
      return true;
    }
    const std::string Printed = exprStr(*Stmt.Dst);
    emitIndent(Indent);
    OS << "{\n";
    emitIndent(Indent + 1);
    OS << "const void *neverd_go_data;\n";
    emitIndent(Indent + 1);
    OS << "const void *neverd_go_type = " << goSupportRoutine(Kind) << "("
       << Eligible << ", &neverd_go_data);\n";
    emitIndent(Indent + 1);
    OS << "__builtin_memcpy((char *)&" << Printed
       << ", &neverd_go_type, sizeof neverd_go_type);\n";
    emitIndent(Indent + 1);
    OS << "__builtin_memcpy((char *)&" << Printed
       << " + sizeof neverd_go_type, &neverd_go_data, sizeof "
          "neverd_go_data);\n";
    emitIndent(Indent);
    OS << "}\n";
    return true;
  }
  // A routine's value takes the call's place in the statement, as a word;
  // one whose destination the C declares nothing for prints alone.
  if (routineReturnsValue(Kind)) {
    bool Assigns = Stmt.Kind == StmtKind::Return ||
                   (Stmt.Kind == StmtKind::Assign && Stmt.Dst &&
                    !Analysis.OmittedCallResults.count(&Stmt));
    if (Assigns && Stmt.Kind == StmtKind::Assign &&
        (Stmt.Dst->Kind == ExprKind::Var || Stmt.Dst->Kind == ExprKind::Phi)) {
      const std::string Dest = varName(Stmt.Dst->Var);
      Assigns = isEmittedParamName(Dest) || DeclaredCNames.count(Dest) ||
                DeclaredCNames.count(printedForwardedVar(Dest, 0));
    }
    if (Assigns) {
      MedVar Value;
      Value.Kind = MedVar::Temp;
      Value.Id = RoutineValueVarId;
      Value.Size = getTargetRegInfo(Opts.TheArch).PointerSize;
      SubstitutedVarNames[Value.Id] = "(uintptr_t)" + Text;
      llvm::scope_exit Forget(
          [this] { SubstitutedVarNames.erase(RoutineValueVarId); });
      HighStmt Copy = Stmt;
      auto Read = HighExpr::makeVar(
          Value, NdType::makeInt(Value.Size, /*Signed=*/false));
      if (Stmt.Kind == StmtKind::Return)
        Copy.RetVal = Read;
      else
        Copy.Val = Read;
      writeStmt(Copy, Indent);
      return true;
    }
  }
  emitIndent(Indent);
  OS << Text << ";\n";
  // Where the routine returns nothing, as neverd_go_deferreturn, the register
  // the call's result stands for holds what the runtime's entry left in it,
  // which nothing reads: a function with results loads them from its frame
  // after deferreturn, and the callers of one without read none. Any value
  // is faithful, so 0 stands for it, as in LLVM C.
  if (!routineReturnsValue(Kind) && !goSupportCallEnds(Kind) &&
      Stmt.Kind == StmtKind::Assign && Stmt.Dst &&
      (Stmt.Dst->Kind == ExprKind::Var || Stmt.Dst->Kind == ExprKind::Phi) &&
      !Analysis.OmittedCallResults.count(&Stmt)) {
    const std::string Dest = varName(Stmt.Dst->Var);
    if (isEmittedParamName(Dest) || DeclaredCNames.count(Dest) ||
        DeclaredCNames.count(printedForwardedVar(Dest, 0)) ||
        DeferredUnknownFlags.count(Dest)) {
      auto Zero = HighExpr::makeConst(0, Stmt.Dst->Var.Size);
      Zero->Type = Stmt.Dst->Type ? Stmt.Dst->Type
                                  : NdType::makeInt(Stmt.Dst->Var.Size, false);
      HighStmt Copy = Stmt;
      Copy.Val = std::move(Zero);
      writeStmt(Copy, Indent);
    }
  }
  return true;
}

void HighCWriter::writeGoSupport(const HighFunc &Func) {
  const GoRoutinesCalled Called = goRoutinesCalled(Func);
  // The routines the function's C calls, in the header's order.
  std::set<std::string> Routines;
  if (Called.GetContext)
    Routines.insert("neverd_go_get_context");
  if (Called.SetContext)
    Routines.insert("neverd_go_set_context");
  if (GoLowered) {
    for (const auto &[Stmt, Call] : GoLowered->Calls)
      Routines.insert(goSupportRoutine(Call, Opts.Image));
    if (Func.GoSource->Defers)
      Routines.insert({Func.GoSource->OpenSlotList.empty()
                           ? "neverd_go_enter"
                           : "neverd_go_enter_slots",
                       "neverd_go_resume", "neverd_go_end"});
    if (Func.GoSource->Recovers)
      Routines.insert("neverd_go_claim");
    if (!Func.GoSource->SavedCalls.empty())
      Routines.insert("neverd_go_bind_defer");
    if (!Func.GoSource->RegisteredCalls.empty())
      Routines.insert("neverd_go_deferproc_words");
    if (!GoLowered->Wrapped.empty())
      Routines.insert("neverd_go_wrap");
  }
  GoSupportWritten = !Routines.empty();
  // The support header's own declarations, which a unit that includes it
  // repeats, as C allows: a function takes the lines of those it calls.
  bool Typedef = false;
  for (const llvm::StringRef Name : goSupportRoutineNames()) {
    if (!Routines.count(Name.str()))
      continue;
    const llvm::StringRef Declaration = goSupportDeclaration(Name);
    if (!Typedef && Declaration.contains("neverd_go_frame")) {
      OS << GoSupportFrameTypedef << "\n";
      Typedef = true;
    }
    OS << Declaration << "\n";
  }
}
