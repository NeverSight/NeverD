//===- HighCMsvcExceptions.cpp - Microsoft C++ exceptions in the C view ---===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// A function with Microsoft C++ exception tables (__CxxFrameHandler3 or
/// __CxxFrameHandler4) is in a state at each of its calls; the tables say
/// which try blocks a state is in and which unwind action leaves each state,
/// and its catch blocks and unwind actions are funclets the runtime calls with
/// the function's establisher frame. The C view states that with
/// neverd_eh_msvc_invoke (resources/c-support/neverd_eh_msvc.h): each call in a
/// state calls through it, with the state, the function's tables and the
/// address of the C frame the funclets read as the establisher frame; when a
/// catch takes the exception, the catch block returns where the function goes
/// on, which a switch jumps to. A throw states its ThrowInfo again with
/// addresses (neverd_eh_msvc_throw_info), since the image's records hold
/// offsets from the image. The calls share the thunks and argument records
/// of the Itanium bridge (HighCItaniumExceptions.cpp).
//===----------------------------------------------------------------------===//

#include "../../CExceptionSupport.h"
#include "../HighCWriter.h"

#include "neverd/decode/Decoder.h"
#include "neverd/ir/TargetRegInfo.h"
#include "neverd/ir/med/MedSetjmpFrame.h"
#include "neverd/libc/LibCNames.h"
#include "neverd/loader/COFF/MsvcCxxStates.h"
#include "neverd/loader/COFF/RTTI.h"
#include "neverd/loader/COFF/X64UnwindFrame.h"

#include "llvm/ADT/StringExtras.h"

#include <functional>
#include <stdexcept>

namespace neverd {
namespace {

[[noreturn]] void refuse(const std::string &Why) {
  throw std::invalid_argument("Microsoft C++ exception flow has no C form: " +
                              Why);
}

std::string hex(va_t Address) { return "0x" + llvm::utohexstr(Address); }

/// The interface, as resources/c-support/neverd_eh_msvc.h declares it, which
/// the C prints before the tables so that it compiles alone.
constexpr const char *SupportInterface = R"c(#ifndef NEVERD_EH_MSVC_H
#define NEVERD_EH_MSVC_H
#include <stdint.h>
#define NEVERD_EH_MSVC_NONE 0
#define NEVERD_EH_MSVC_FUNCLET 1
#define NEVERD_EH_MSVC_DESTROY 2
#define NEVERD_EH_MSVC_DESTROY_POINTER 3
typedef struct neverd_eh_msvc_unwind {
    intptr_t to_state;
    intptr_t kind;
    void (*action)(void);
    intptr_t object;
} neverd_eh_msvc_unwind;
typedef struct neverd_eh_msvc_handler {
    intptr_t adjectives;
    const char *type;
    intptr_t object;
    uintptr_t (*block)(uintptr_t unused, uintptr_t frame);
    uintptr_t continuations[2];
    intptr_t continuation_count;
} neverd_eh_msvc_handler;
typedef struct neverd_eh_msvc_try {
    intptr_t low, high, catch_high;
    const neverd_eh_msvc_handler *handlers;
    intptr_t count;
} neverd_eh_msvc_try;
typedef struct neverd_eh_msvc_jump {
    uintptr_t address;
    intptr_t state;
} neverd_eh_msvc_jump;
typedef struct neverd_eh_msvc_function {
    const neverd_eh_msvc_unwind *unwind;
    intptr_t states;
    const neverd_eh_msvc_try *tries;
    intptr_t try_count;
    intptr_t terminates;
    const neverd_eh_msvc_jump *jumps;
    intptr_t jump_count;
} neverd_eh_msvc_function;
int neverd_eh_msvc_invoke(void (*thunk)(void *), void *context,
                          const neverd_eh_msvc_function *function,
                          intptr_t state, intptr_t floor, void *frame,
                          uintptr_t *continuation);
typedef struct neverd_eh_msvc_catchable {
    uint32_t properties;
    const char *type;
    int32_t offset, vbtable, vbentry;
    int32_t size;
    void (*copy)(void);
} neverd_eh_msvc_catchable;
typedef struct neverd_eh_msvc_throw {
    uint32_t attributes;
    void (*destroy)(void);
    const neverd_eh_msvc_catchable *types;
    intptr_t count;
    void *built;
} neverd_eh_msvc_throw;
void *neverd_eh_msvc_throw_info(neverd_eh_msvc_throw *info);
#endif
)c";

/// \p Text as a C string literal.
std::string cString(llvm::StringRef Text) {
  std::string Literal = "\"";
  llvm::raw_string_ostream OS(Literal);
  OS.write_escaped(Text);
  OS.flush();
  return Literal + "\"";
}

} // namespace

bool HighCWriter::lowersMsvcExceptions(const HighFunc &Func) const {
  // The tables are read against the image (collectMsvcExceptionReferences
  // decides what they name): without one the C keeps the readable form.
  if (!Opts.Image || Opts.StructuredExceptionSyntax || !EmitFunctionWrapper ||
      !hasMsvcCExceptionSupport(Opts.TheArch, Opts.Format) ||
      Opts.Format != BinaryFormat::COFF || !Func.ExceptionMetadata ||
      !Func.ExceptionMetadata->Cxx)
    return false;
  const ExceptionFunction &EH = *Func.ExceptionMetadata;
  return coff_loader::msvcSourceCxxPersonality(EH.Personality) &&
         !MsvcRefusals.count(&Func);
}

std::string HighCWriter::imageFunctionSymbol(va_t Address) {
  if (!Opts.Image)
    return {};
  if (!SharedFunctionSymbols && !OwnFunctionSymbols)
    OwnFunctionSymbols = collectImageFunctionSymbols(*Opts.Image);
  const HighCImageFunctionSymbols &Symbols =
      SharedFunctionSymbols ? *SharedFunctionSymbols : *OwnFunctionSymbols;
  // Only a name the image states is a symbol the program links: a name
  // NeverD made up (sub_...), an analysis or a user gave names nothing.
  const auto Found = Symbols.find(Address);
  return Found == Symbols.end() || Found->second->Origin != NameOrigin::Stated
             ? std::string()
             : Found->second->Name;
}

void HighCWriter::collectMsvcExceptionReferences(
    const std::vector<HighFunc> &Funcs) {
  MsvcThrowOperands.clear();
  MsvcThrowInfos.clear();
  MsvcFunctionSymbols.clear();
  MsvcCatchBlocks.clear();
  MsvcRefusals.clear();
  if (!Opts.Image || Opts.StructuredExceptionSyntax ||
      !hasMsvcCExceptionSupport(Opts.TheArch, Opts.Format))
    return;
  // Tables with no executable C form keep their readable form, saying why
  // (writeAnalysisOnlyFunction). A function and its catch funclets share
  // one FuncInfo and its states: they are lowered together or not at all.
  std::map<va_t, std::string> RefusedTables;
  for (const HighFunc &Func : Funcs) {
    if (!lowersMsvcExceptions(Func))
      continue;
    try {
      planMsvcInvokes(Func, /*Record=*/false);
    } catch (const std::invalid_argument &Refusal) {
      MsvcRefusals.emplace(&Func, Refusal.what());
      RefusedTables.emplace(Func.ExceptionMetadata->Cxx->NativeFuncInfoVA,
                            Refusal.what());
    }
  }
  // A function the tables or a throw name: one the unit defines is declared
  // before the bodies; another by the image's symbol, as an address alone,
  // since its C name can be an overload's (`Derived_ctor` for two
  // constructors).
  auto Defines = [&](va_t Address) {
    return llvm::any_of(Funcs, [&](const HighFunc &Func) {
      return Func.Entry == Address && !Func.Name.empty();
    });
  };
  auto NoteFunction = [&](va_t Address) {
    if (Defines(Address)) {
      noteFunctionAddress(Address, Funcs, true);
      return;
    }
    if (std::string Symbol = imageFunctionSymbol(Address); !Symbol.empty())
      MsvcFunctionSymbols.emplace(Address, std::move(Symbol));
  };
  // The funclets the tables of a function the C lowers name: the C names
  // them in its tables, before their definitions.
  for (const HighFunc &Func : Funcs) {
    if (!lowersMsvcExceptions(Func))
      continue;
    const CxxExceptionInfo &Cxx = *Func.ExceptionMetadata->Cxx;
    for (const CxxUnwindAction &Action : Cxx.UnwindMap)
      if (Action.Kind != CxxUnwindAction::ActionKind::None && Action.ActionVA)
        NoteFunction(Action.ActionVA);
    for (const CxxTryBlock &Try : Cxx.TryBlocks)
      for (const CxxCatchHandler &Handler : Try.Handlers)
        if (Handler.HandlerVA) {
          MsvcCatchBlocks.insert(Handler.HandlerVA);
          NoteFunction(Handler.HandlerVA);
        }
  }
  // Each throw whose ThrowInfo the image holds: the C states it again, and
  // the functions it names, its destructor and copy constructors.
  // A rejected table keeps its original throw operands. Rebuilding them
  // would announce the bridge even in an analysis-only projection.
  for (const HighFunc &Func : Funcs) {
    if (MsvcRefusals.count(&Func) ||
        (Func.ExceptionMetadata && Func.ExceptionMetadata->Cxx &&
         Func.ExceptionMetadata->Cxx->NativeFuncInfoVA &&
         RefusedTables.count(Func.ExceptionMetadata->Cxx->NativeFuncInfoVA)))
      continue;
    walkStmts(Func.Body, [&](const HighStmt &S) {
      forEachExpr(S, [&](const ExprPtr &Root) {
        std::function<void(const HighExpr &)> Visit = [&](const HighExpr &E) {
          if (E.Kind == ExprKind::Call && E.Operands.size() == 2 &&
              E.Operands[1] && E.IntrinsicId == Intrinsic::None &&
              stripLeadingUnderscores(callIdentifier(E)) == "CxxThrowException")
            if (const std::optional<va_t> Address =
                    constAddress(*E.Operands[1]);
                Address && *Address) {
              auto Known = MsvcThrowInfos.find(*Address);
              if (Known == MsvcThrowInfos.end()) {
                std::optional<coff_loader::X64ThrowInfo> Info =
                    coff_loader::readMsvcThrowInfo(*Opts.Image, *Address);
                auto Nameable = [&](va_t Callback) {
                  return Defines(Callback) ||
                         !imageFunctionSymbol(Callback).empty();
                };
                if (auto Why = coff_loader::msvcThrowInfoRefusal(*Address, Info,
                                                                 Nameable);
                    !Why.empty()) {
                  std::string Reason =
                      "Microsoft C++ exception flow has no C form: " + Why;
                  MsvcRefusals.emplace(&Func, Reason);
                  if (Func.ExceptionMetadata && Func.ExceptionMetadata->Cxx)
                    RefusedTables.emplace(
                        Func.ExceptionMetadata->Cxx->NativeFuncInfoVA,
                        std::move(Reason));
                } else {
                  for (va_t Callback : Info->callbacks())
                    NoteFunction(Callback);
                  Known =
                      MsvcThrowInfos.emplace(*Address, std::move(*Info)).first;
                }
              }
              if (Known != MsvcThrowInfos.end())
                MsvcThrowOperands.emplace(E.Operands[1].get(), *Address);
            }
          E.forEachChildExpr([&](const ExprPtr &Child) {
            if (Child)
              Visit(*Child);
          });
        };
        if (Root)
          Visit(*Root);
      });
    });
  }
  for (const HighFunc &Func : Funcs)
    if (Func.ExceptionMetadata && Func.ExceptionMetadata->Cxx &&
        !MsvcRefusals.count(&Func))
      if (const auto Shared =
              RefusedTables.find(Func.ExceptionMetadata->Cxx->NativeFuncInfoVA);
          Shared != RefusedTables.end() && Shared->first)
        MsvcRefusals.emplace(&Func, Shared->second);
}

std::string HighCWriter::msvcThrowDescriptor(va_t ThrowInfo) const {
  return functionIdentifier(*CurrentFunc) + "_eh_throw_" +
         llvm::utohexstr(ThrowInfo);
}

void HighCWriter::collectMsvcInvokes(const HighFunc &Func) {
  MsvcInvokes.clear();
  MsvcSetjmps.clear();
  MsvcSetjmpStates.clear();
  MsvcFunctionTable.clear();
  MsvcEstablisherBytes = 0;
  MsvcEstablisherFrame.clear();
  MsvcContinuationJumps.clear();
  MsvcSupportWritten = false;
  MsvcFloor = -1;
  MsvcCatchFunclet = false;
  MsvcFrameParam = -1;
  if (lowersMsvcExceptions(Func))
    planMsvcInvokes(Func, /*Record=*/true);
}

void HighCWriter::planMsvcInvokes(const HighFunc &Func, bool Record) {
  MsvcFloor = -1;
  MsvcCatchFunclet = false;
  MsvcFrameParam = -1;
  MsvcEstablisherBytes = 0;
  const ExceptionFunction &EH = *Func.ExceptionMetadata;
  const CxxExceptionInfo &Cxx = *EH.Cxx;
  if (std::string Why = coff_loader::msvcCxxTablesRefusal(
          EH, *Opts.Image, Func.ArmCxxLocalBytes);
      !Why.empty())
    refuse(Why);
  // What the tables name, as C names them (writeMsvcSupport).
  auto Nameable = [&](va_t Address) {
    return DefinedFunctionsByAddress.count(Address) ||
           !imageFunctionSymbol(Address).empty();
  };
  for (const CxxUnwindAction &Action : Cxx.UnwindMap)
    if (Action.Kind != CxxUnwindAction::ActionKind::None && Action.ActionVA &&
        !Nameable(Action.ActionVA))
      refuse("the unwind action at " + hex(Action.ActionVA) +
             " is in no function of the unit and has no symbol");
  for (const CxxTryBlock &Try : Cxx.TryBlocks)
    for (const CxxCatchHandler &Handler : Try.Handlers)
      if (!Handler.HandlerVA || !Nameable(Handler.HandlerVA))
        refuse("the catch block at " + hex(Handler.HandlerVA) +
               " is in no function of the unit and has no symbol");
  // An unwind action's calls stay plain; a catch block passes on the frame
  // it is given and unwinds down to its floor (msvcCxxPart).
  const coff_loader::MsvcCxxPart Part =
      coff_loader::msvcCxxPart(Cxx, Func.Entry);
  if (Part.Role == coff_loader::MsvcCxxRole::UnwindAction || Cxx.IPMap.empty())
    return;
  MsvcCatchFunclet = Part.Role == coff_loader::MsvcCxxRole::CatchBlock;
  MsvcFloor = Part.Floor;
  if (MsvcCatchFunclet) {
    const auto &Registers =
        getTargetRegInfo(Opts.TheArch).integerParamRegs(Opts.Format);
    for (size_t I = 0; I < Func.Params.size(); ++I)
      if (Registers.size() > 1 && Func.Params[I].RegOff == Registers[1])
        MsvcFrameParam = static_cast<int>(I);
  } else if (Opts.TheArch == Arch::X64) {
    // The runtime gives the funclets the establisher frame: the stack
    // pointer after the allocations the unwind codes record, or before the
    // frame register is set.
    llvm::Expected<X64UnwindFrame> Frame =
        decodeX64UnwindFrame(EH, /*AllowFrameRegister=*/true);
    if (!Frame) {
      const std::string Why = llvm::toString(Frame.takeError());
      refuse("its unwind codes state no fixed frame (" + Why + ")");
    }
    MsvcEstablisherBytes = Frame->EstablisherBytes;
  }

  Decoder Decode;
  if (!Decode.init(*Opts.Image))
    refuse("its instructions cannot be decoded");
  Decode.setDetail(false);
  auto CallStateIP = [&](va_t Call) -> va_t {
    const Segment *Seg = Opts.Image->getSegmentFor(Call);
    if (!Seg || !Seg->isExecutable() || Call < Seg->VA ||
        Call - Seg->VA >= Seg->Data.size())
      refuse("the call at " + hex(Call) + " is not code of the image");
    const size_t Offset = static_cast<size_t>(Call - Seg->VA);
    DecodedInsn Instruction{};
    const int Size =
        Decode.decodeOneLight(Seg->Data.data() + Offset,
                              Seg->Data.size() - Offset, Call, Instruction);
    if (Size <= 0)
      refuse("the call at " + hex(Call) + " does not decode");
    return coff_loader::msvcCxxCallIP(Opts.TheArch, Call,
                                      static_cast<va_t>(Size));
  };
  auto StateAt = [&](va_t Address) {
    return coff_loader::msvcCxxStateAt(Cxx, Address);
  };
  // Where a catch block of a try that holds a state returns: the
  // continuations the analysis found (CxxContinuationTargets), those FH4
  // tables give, and the constant addresses the unit's catch funclet
  // returns, each code of this function, which holds the try.
  auto ContinuationsOf = [&](int32_t State, va_t Call) {
    std::vector<va_t> Continuations;
    auto Note = [&](va_t Continuation) {
      if (!EH.ownsCode(Continuation))
        refuse("the continuation at " + hex(Continuation) +
               " is not code of the function");
      if (!llvm::is_contained(Continuations, Continuation))
        Continuations.push_back(Continuation);
    };
    for (const CxxTryBlock &Try : Cxx.TryBlocks) {
      if (!coff_loader::msvcCxxTryMeets(Try, State, MsvcFloor))
        continue;
      for (const CxxCatchHandler &Handler : Try.Handlers) {
        const auto Funclet = DefinedFunctionsByAddress.find(Handler.HandlerVA);
        if (Funclet != DefinedFunctionsByAddress.end() &&
            Funclet->second->DoesNotReturn)
          continue;
        for (va_t Continuation : Func.CxxContinuationTargets)
          Note(Continuation);
        for (va_t Continuation : Handler.ContinuationVAs)
          Note(Continuation);
        if (Funclet != DefinedFunctionsByAddress.end()) {
          const std::optional<std::vector<va_t>> &Returns =
              Funclet->second->CxxCatchReturns;
          if (!Returns)
            refuse("the catch block at " + hex(Handler.HandlerVA) +
                   " returns a continuation its code computes");
          // Below the count of the continuations its handler lists, what the
          // block returns is the index of one (neverd_eh_msvc_catch).
          for (va_t Continuation : *Returns)
            if (Continuation >= Handler.ContinuationVAs.size())
              Note(Continuation);
        }
        if (Continuations.empty())
          refuse("the catch at " + hex(Handler.HandlerVA) + " of the call at " +
                 hex(Call) +
                 " returns where neither the tables nor its code say");
      }
    }
    llvm::sort(Continuations);
    return Continuations;
  };

  // Where statements begin, as labels print (writeStmts).
  std::set<va_t> Starts;
  walkStmts(Func.Body, [&](const HighStmt &S) {
    Starts.insert(S.Addr);
    if (S.Kind == StmtKind::While)
      Starts.insert(S.LoopHeaderAddr);
  });

  // A setjmp stays a call of the function, wherever it stands: it raises
  // nothing, and a thunk that made it has returned by the time of the jump.
  // The unwind of a longjmp that returns from it stops at its state, where
  // that is not the one the function's invokes unwind to in any case.
  auto IsSetjmp = [](const HighExpr &E) {
    return E.Kind == ExprKind::Call && E.IntrinsicId == Intrinsic::None &&
           !E.IsTailCall && E.CallSiteAddr &&
           libc::isReturnsTwiceFunction(E.CallTarget);
  };
  auto NoteSetjmp = [&](const HighExpr &E) {
    const int32_t State = StateAt(CallStateIP(E.CallSiteAddr));
    if (State == MsvcFloor)
      return;
    const HighExpr *Frame = E.Operands.size() == kSetjmpFrameArgument + 1
                                ? E.Operands[kSetjmpFrameArgument].get()
                                : nullptr;
    // A longjmp to a buffer that keeps no frame unwinds nothing.
    if (Frame && Frame->Kind == ExprKind::Const && !Frame->ConstVal)
      return;
    if (Frame)
      Frame = peelIntegerViewOps(Frame);
    if (!Frame || !namesOwnFrame(*Frame) ||
        Frame->CallTarget != establisherFrameBuiltin(Opts.TheArch))
      refuse("the setjmp at " + hex(E.CallSiteAddr) +
             " keeps a frame that is not known to be the function's");
    if (!Record)
      return;
    MsvcSetjmps.emplace(&E, MsvcSetjmpStates.size());
    MsvcSetjmpStates.push_back(State);
  };

  // Every other call in a state is the value of its own statement, which
  // writeItaniumInvoke prints.
  std::function<void(const HighExpr &, const HighExpr *)> CheckNested =
      [&](const HighExpr &E, const HighExpr *Statement) {
        if (IsSetjmp(E)) {
          NoteSetjmp(E);
        } else if (&E != Statement && E.Kind == ExprKind::Call &&
                   E.IntrinsicId == Intrinsic::None && !E.IsTailCall &&
                   !namesOwnFrame(E)) {
          if (!E.CallSiteAddr)
            refuse("a call no instruction makes cannot be told in a state");
          if (EH.GSCookie || Cxx.IsNoExcept ||
              StateAt(CallStateIP(E.CallSiteAddr)) >= 0)
            refuse("the call at " + hex(E.CallSiteAddr) +
                   " is part of an expression");
        }
        E.forEachChildExpr([&](const ExprPtr &Child) {
          if (Child)
            CheckNested(*Child, Statement);
        });
      };
  walkStmts(Func.Body, [&](const HighStmt &S) {
    const HighExpr *Call = itaniumStatementCall(S);
    if (Call && (Call->IntrinsicId != Intrinsic::None || Call->IsTailCall ||
                 namesOwnFrame(*Call)))
      Call = nullptr;
    forEachExpr(S, [&](const ExprPtr &E) {
      if (E)
        CheckNested(*E, Call);
    });
    if (!Call || IsSetjmp(*Call))
      return;
    if (!Call->CallSiteAddr)
      refuse("a call no instruction makes cannot be told in a state");
    const int32_t State = StateAt(CallStateIP(Call->CallSiteAddr));
    // A call in no state passes the frame plainly, unless the frame checks
    // its cookie or, noexcept, ends the program at what reaches it.
    if (State < 0 && !EH.GSCookie && !Cxx.IsNoExcept)
      return;
    std::vector<va_t> Continuations =
        ContinuationsOf(State, Call->CallSiteAddr);
    // A continuation the body holds no code at has no label to jump to:
    // the analysis did not take it as an entry of the function.
    for (va_t Continuation : Continuations)
      if (!Starts.count(Continuation))
        refuse("the continuation at " + hex(Continuation) +
               " begins no statement of the function");
    if (MsvcCatchFunclet && MsvcFrameParam < 0)
      refuse("the catch block reads no establisher frame to pass on");
    if (!Record)
      return;
    ItaniumInvokes.emplace(&S, ItaniumInvoke());
    MsvcInvokes.emplace(&S, MsvcInvoke{State, std::move(Continuations)});
    ItaniumCallSites.insert(Call->CallSiteAddr);
  });
  // With no call to unwind from, no state is left.
  if (MsvcInvokes.empty())
    MsvcSetjmps.clear();
  else if (Record)
    MsvcFunctionTable = functionIdentifier(Func) + "_eh";
}

std::string HighCWriter::msvcSetjmpText(const HighExpr &E, size_t Place) {
  return "neverd_eh_msvc_setjmp((void *)(" + exprStr(*E.Operands[0]) +
         "), (void *)(" + exprStr(*E.Operands[kSetjmpFrameArgument]) + "), &" +
         MsvcFunctionTable + "_jumps[" + std::to_string(Place) + "], (void *)" +
         callIdentifier(E) + ")";
}

void HighCWriter::writeMsvcSupport(const HighFunc &Func) {
  // The descriptors of the function's throws.
  std::set<va_t> Throws;
  walkStmts(Func.Body, [&](const HighStmt &S) {
    forEachExpr(S, [&](const ExprPtr &Root) {
      std::function<void(const HighExpr &)> Visit = [&](const HighExpr &E) {
        if (auto It = MsvcThrowOperands.find(&E); It != MsvcThrowOperands.end())
          Throws.insert(It->second);
        E.forEachChildExpr([&](const ExprPtr &Child) {
          if (Child)
            Visit(*Child);
        });
      };
      if (Root)
        Visit(*Root);
    });
  });
  if (Throws.empty() && MsvcFunctionTable.empty())
    return;
  MsvcSupportWritten = true;
  OS << SupportInterface;
  if (Func.ExceptionMetadata && Func.ExceptionMetadata->GSCookie &&
      !MsvcFunctionTable.empty())
    OS << "int neverd_eh_msvc_invoke_gs(void (*)(void *), void *, "
          "const neverd_eh_msvc_function *, intptr_t, intptr_t, void *, "
          "uintptr_t *, const void *, intptr_t, intptr_t);\n";
  if (!MsvcSetjmps.empty())
    OS << "intptr_t neverd_eh_msvc_setjmp(void *, void *, "
          "neverd_eh_msvc_jump *, void *)\n"
          "    __attribute__((returns_twice));\n";
  // Each function the tables or the throws name: the unit's definition, or
  // the address of the image's symbol (collectMsvcExceptionReferences),
  // declared before the tables.
  std::map<va_t, std::string> Names;
  auto Name = [&](va_t Address, llvm::StringRef What) {
    if (!Address || Names.count(Address))
      return;
    if (const auto Target = FunctionAddressNames.find(Address);
        Target != FunctionAddressNames.end() && Target->second.Definition) {
      Names.emplace(Address, functionAddressIdentifier(Target->second));
      return;
    }
    const auto Symbol = MsvcFunctionSymbols.find(Address);
    if (Symbol == MsvcFunctionSymbols.end())
      refuse("the " + What.str() + " at " + hex(Address) +
             " has no symbol and is not in the unit");
    const std::string Alias = "neverd_eh_code_" + llvm::utohexstr(Address);
    OS << "extern unsigned char " << Alias << "[] __asm__(\"";
    OS.write_escaped(Symbol->second);
    OS << "\");\n";
    Names.emplace(Address, Alias);
  };
  for (va_t Address : Throws) {
    const coff_loader::X64ThrowInfo &Info = MsvcThrowInfos.at(Address);
    Name(Info.Destructor, "destructor");
    for (const coff_loader::X64CatchableType &Type : Info.CatchableTypes)
      Name(Type.CopyFunction, "copy constructor");
  }
  if (!MsvcFunctionTable.empty()) {
    for (const CxxUnwindAction &Action : Func.ExceptionMetadata->Cxx->UnwindMap)
      if (Action.Kind != CxxUnwindAction::ActionKind::None)
        Name(Action.ActionVA, "unwind action");
    for (const CxxTryBlock &Try : Func.ExceptionMetadata->Cxx->TryBlocks)
      for (const CxxCatchHandler &Handler : Try.Handlers)
        Name(Handler.HandlerVA, "catch block");
  }
  auto FunctionNamed = [&](va_t Address, llvm::StringRef) {
    return Names.at(Address);
  };
  for (va_t Address : Throws) {
    const coff_loader::X64ThrowInfo &Info = MsvcThrowInfos.at(Address);
    const std::string Name = msvcThrowDescriptor(Address);
    OS << "static const neverd_eh_msvc_catchable " << Name << "_types[] = {";
    for (size_t I = 0; I < Info.CatchableTypes.size(); ++I) {
      const coff_loader::X64CatchableType &Type = Info.CatchableTypes[I];
      OS << (I ? ", " : "") << "{0x" << llvm::utohexstr(Type.Properties) << ", "
         << cString(Type.DecoratedName) << ", " << Type.MemberDisplacement
         << ", " << Type.VBTableDisplacement << ", " << Type.VBEntryDisplacement
         << ", " << Type.Size << ", ";
      if (Type.CopyFunction)
        OS << "(void (*)(void))"
           << FunctionNamed(Type.CopyFunction, "copy constructor");
      else
        OS << "0";
      OS << "}";
    }
    OS << "};\n";
    OS << "static neverd_eh_msvc_throw " << Name << " = {0x"
       << llvm::utohexstr(Info.Attributes) << ", ";
    if (Info.Destructor)
      OS << "(void (*)(void))" << FunctionNamed(Info.Destructor, "destructor");
    else
      OS << "0";
    OS << ", " << Name << "_types, " << Info.CatchableTypes.size() << ", 0};\n";
  }
  if (MsvcFunctionTable.empty())
    return;

  const CxxExceptionInfo &Cxx = *Func.ExceptionMetadata->Cxx;
  const std::string &Table = MsvcFunctionTable;
  const auto Funclet =
      coff_loader::msvcCxxFuncletOffset(*Func.ExceptionMetadata, Opts.Image);
  if (!Funclet)
    refuse("the parent frame of an ARM64 cleanup is unknown");
  OS << "static const neverd_eh_msvc_unwind " << Table << "_unwind[] = {";
  for (size_t I = 0; I < Cxx.UnwindMap.size(); ++I) {
    const CxxUnwindAction &Action = Cxx.UnwindMap[I];
    OS << (I ? ", " : "") << "{" << Action.ToState << ", ";
    if (Action.Kind == CxxUnwindAction::ActionKind::None || !Action.ActionVA) {
      OS << "NEVERD_EH_MSVC_NONE, 0, 0}";
      continue;
    }
    switch (Action.Kind) {
    case CxxUnwindAction::ActionKind::Direct:
      OS << "NEVERD_EH_MSVC_FUNCLET";
      break;
    case CxxUnwindAction::ActionKind::DestructorWithObject:
      OS << "NEVERD_EH_MSVC_DESTROY";
      break;
    case CxxUnwindAction::ActionKind::DestructorWithObjectPointer:
      OS << "NEVERD_EH_MSVC_DESTROY_POINTER";
      break;
    case CxxUnwindAction::ActionKind::None:
      break;
    }
    OS << ", (void (*)(void))"
       << FunctionNamed(Action.ActionVA, "unwind action") << ", "
       << (Action.isDestructor() ? Action.ObjectOffset : *Funclet) << "}";
  }
  OS << "};\n";
  for (size_t I = 0; I < Cxx.TryBlocks.size(); ++I) {
    const CxxTryBlock &Try = Cxx.TryBlocks[I];
    OS << "static const neverd_eh_msvc_handler " << Table << "_try_" << I
       << "[] = {";
    for (size_t J = 0; J < Try.Handlers.size(); ++J) {
      // The tables' rules held when the function was planned
      // (msvcCxxTablesRefusal): the image holds each type's name.
      const CxxCatchHandler &Handler = Try.Handlers[J];
      std::string Type = "0";
      if (Handler.TypeDescriptorVA)
        Type = cString(*coff_loader::readTypeDescriptorName(
            *Opts.Image, Handler.TypeDescriptorVA));
      OS << (J ? ", " : "") << "{0x"
         << llvm::utohexstr(
                coff_loader::msvcSourceHandlerFlags(*Opts.Image, Cxx, Handler))
         << ", " << Type << ", " << Handler.CatchObjectOffset
         << ", (uintptr_t (*)(uintptr_t, uintptr_t))"
         << FunctionNamed(Handler.HandlerVA, "catch block") << ", {";
      for (size_t K = 0; K < coff_loader::kMsvcFH4Continuations; ++K)
        OS << (K ? ", " : "")
           << (K < Handler.ContinuationVAs.size()
                   ? hex(Handler.ContinuationVAs[K])
                   : std::string("0"));
      OS << "}, " << Handler.ContinuationVAs.size() << "}";
    }
    OS << "};\n";
  }
  OS << "static const neverd_eh_msvc_try " << Table << "_tries[] = {";
  for (size_t I = 0; I < Cxx.TryBlocks.size(); ++I) {
    const CxxTryBlock &Try = Cxx.TryBlocks[I];
    OS << (I ? ", " : "") << "{" << Try.TryLow << ", " << Try.TryHigh << ", "
       << Try.CatchHigh << ", " << Table << "_try_" << I << ", "
       << Try.Handlers.size() << "}";
  }
  OS << "};\n";
  if (!MsvcSetjmps.empty()) {
    OS << "static neverd_eh_msvc_jump " << Table << "_jumps[] = {";
    for (size_t I = 0; I < MsvcSetjmpStates.size(); ++I)
      OS << (I ? ", " : "") << "{0, " << MsvcSetjmpStates[I] << "}";
    OS << "};\n";
  }
  OS << "static const neverd_eh_msvc_function " << Table << " = {" << Table
     << "_unwind, " << Cxx.UnwindMap.size() << ", "
     << (Cxx.TryBlocks.empty() ? std::string("0") : Table + "_tries") << ", "
     << Cxx.TryBlocks.size() << ", " << (Cxx.IsNoExcept ? 1 : 0);
  if (!MsvcSetjmps.empty())
    OS << ", " << Table << "_jumps, " << MsvcSetjmps.size();
  OS << "};\n";
}

void HighCWriter::writeMsvcInvokeCall(const HighStmt &Stmt,
                                      const std::string &Thunk, int Indent) {
  const MsvcInvoke &Invoke = MsvcInvokes.at(&Stmt);
  // A catch funclet passes the frame it is given, by the name its parameter
  // prints under.
  if (MsvcCatchFunclet && MsvcFrameParam >= 0) {
    MedVar Param;
    Param.Kind = MedVar::Param;
    Param.Id = MsvcFrameParam;
    MsvcEstablisherFrame = "(void *)(uintptr_t)" + varName(Param);
  }
  if (MsvcEstablisherFrame.empty())
    refuse(MsvcCatchFunclet
               ? "the catch block reads no establisher frame to pass on"
               : "its establisher frame has no place in the C frame");
  emitIndent(Indent);
  OS << "uintptr_t neverd_eh_continuation;\n";
  emitIndent(Indent);
  const auto &EH = *CurrentFunc->ExceptionMetadata;
  OS << "if (neverd_eh_msvc_invoke" << (EH.GSCookie ? "_gs" : "") << "("
     << Thunk << ", &neverd_eh_call, &" << MsvcFunctionTable << ", "
     << Invoke.State << ", " << MsvcFloor << ", " << MsvcEstablisherFrame
     << ", &neverd_eh_continuation";
  if (EH.GSCookie) {
    const va_t Address =
        Opts.Image->Base + Opts.Image->DynInfo.SecurityCookieRVA;
    if (auto Backing = imageBackingAddress(Address))
      OS << ", (const void *)(" << *Backing << ")";
    else if (auto Object = imageObjectName(Address))
      OS << ", &" << *Object;
    else
      refuse("the image security cookie has no storage");
    OS << ", " << EH.GSCookie->CookieOffset << ", " << EH.FrameOffset;
  }
  OS << ")) {\n";
  emitIndent(Indent + 1);
  OS << "switch (neverd_eh_continuation) {\n";
  for (va_t Continuation : Invoke.Continuations) {
    emitIndent(Indent + 1);
    OS << "case 0x" << llvm::utohexstr(Continuation) << ": goto L_"
       << llvm::utohexstr(Continuation) << ";\n";
    MsvcContinuationJumps.insert(Continuation);
  }
  emitIndent(Indent + 1);
  OS << "}\n";
  emitIndent(Indent + 1);
  OS << "__builtin_trap(); /* a continuation the tables do not give */\n";
  emitIndent(Indent);
  OS << "}\n";
  // A caught exception has already transferred to its continuation.
  // Only a normal return from the thunk could reach this point.
  if (isNoReturnCallStmt(Stmt)) {
    emitIndent(Indent);
    OS << "__builtin_unreachable();\n";
  }
}

} // namespace neverd
