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

#include "../../../../ir/high/pass/HighFlowGraph.h"
#include "../../CExceptionSupport.h"
#include "../HighCWriter.h"

#include "neverd/decode/Decoder.h"
#include "neverd/ir/TargetRegInfo.h"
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

/// The handler adjectives neverd_eh_msvc.h gives meaning to: HT_IsConst,
/// HT_IsVolatile, HT_IsUnaligned and HT_IsReference, with the values the
/// runtime gives them (NEVERD_EH_MSVC_CONST and the others).
constexpr uint32_t HandlerAdjectives = 0x1 | 0x2 | 0x4 | 0x8;
/// HT_IsStdDotDot: catch (...), which names no type.
constexpr uint32_t CatchAllAdjective = 0x40;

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
} neverd_eh_msvc_handler;
typedef struct neverd_eh_msvc_try {
    intptr_t low, high, catch_high;
    const neverd_eh_msvc_handler *handlers;
    intptr_t count;
} neverd_eh_msvc_try;
typedef struct neverd_eh_msvc_function {
    const neverd_eh_msvc_unwind *unwind;
    intptr_t states;
    const neverd_eh_msvc_try *tries;
    intptr_t try_count;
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
  return (EH.Personality == ExceptionPersonality::CxxFrameHandler3 ||
          EH.Personality == ExceptionPersonality::CxxFrameHandler4) &&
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
  MsvcRefusals.clear();
  if (!Opts.Image || Opts.StructuredExceptionSyntax ||
      Opts.TheArch != Arch::X64 || Opts.Format != BinaryFormat::COFF ||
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
  for (const HighFunc &Func : Funcs)
    if (Func.ExceptionMetadata && Func.ExceptionMetadata->Cxx &&
        !MsvcRefusals.count(&Func))
      if (const auto Shared =
              RefusedTables.find(Func.ExceptionMetadata->Cxx->NativeFuncInfoVA);
          Shared != RefusedTables.end() && Shared->first)
        MsvcRefusals.emplace(&Func, Shared->second);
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
        if (Handler.HandlerVA)
          NoteFunction(Handler.HandlerVA);
  }
  // Each throw whose ThrowInfo the image holds: the C states it again, and
  // the functions it names, its destructor and copy constructors.
  std::map<va_t, size_t> Rewritten;
  for (const HighFunc &Func : Funcs)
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
                    coff_loader::readX64ThrowInfo(*Opts.Image, *Address);
                // A throw whose ThrowInfo names a function the unit does
                // not define and the image states no symbol for keeps the
                // image's record: the C cannot name what it runs.
                auto Nameable = [&](va_t Function) {
                  return !Function || Defines(Function) ||
                         !imageFunctionSymbol(Function).empty();
                };
                if (Info &&
                    (!Nameable(Info->Destructor) ||
                     llvm::any_of(Info->CatchableTypes,
                                  [&](const coff_loader::X64CatchableType &T) {
                                    return !Nameable(T.CopyFunction);
                                  })))
                  Info.reset();
                if (Info) {
                  if (Info->Destructor)
                    NoteFunction(Info->Destructor);
                  for (const coff_loader::X64CatchableType &Type :
                       Info->CatchableTypes)
                    if (Type.CopyFunction)
                      NoteFunction(Type.CopyFunction);
                  Known =
                      MsvcThrowInfos.emplace(*Address, std::move(*Info)).first;
                }
              }
              if (Known != MsvcThrowInfos.end()) {
                MsvcThrowOperands.emplace(E.Operands[1].get(), *Address);
                ++Rewritten[*Address];
              }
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
  if (Rewritten.empty())
    return;
  // A ThrowInfo the C names only where it states it again needs no copy of
  // the image's record, whose offsets would name another image's bytes.
  std::map<va_t, size_t> Named;
  for (const HighFunc &Func : Funcs)
    walkStmts(Func.Body, [&](const HighStmt &S) {
      forEachExpr(S, [&](const ExprPtr &Root) {
        std::function<void(const HighExpr &)> Visit = [&](const HighExpr &E) {
          if (E.Kind == ExprKind::Const)
            if (const std::optional<va_t> Address = constAddress(E);
                Address && Rewritten.count(*Address))
              ++Named[*Address];
          E.forEachChildExpr([&](const ExprPtr &Child) {
            if (Child)
              Visit(*Child);
          });
        };
        if (Root)
          Visit(*Root);
      });
    });
  for (const auto &[Address, Count] : Rewritten)
    if (Named[Address] == Count)
      ImageObjects.erase(Address);
}

std::string HighCWriter::msvcThrowDescriptor(va_t ThrowInfo) const {
  return functionIdentifier(*CurrentFunc) + "_eh_throw_" +
         llvm::utohexstr(ThrowInfo);
}

void HighCWriter::collectMsvcInvokes(const HighFunc &Func) {
  MsvcInvokes.clear();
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
  if (EH.ParseStatus != ExceptionParseStatus::Complete)
    refuse("its tables are incomplete");
  if (!Cxx.hasValidStateGraph())
    refuse("its states do not form one unwind graph");
  if (Cxx.hasExceptionSpecification())
    refuse("it declares an exception specification");
  if (Cxx.HasDynamicStackAlignment)
    refuse("its frame is aligned at run time");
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
  for (const CxxTryBlock &Try : Cxx.TryBlocks) {
    if (Try.Handlers.empty())
      refuse("a try block has no catch");
    for (const CxxCatchHandler &Handler : Try.Handlers) {
      if (!Handler.HandlerVA || !Nameable(Handler.HandlerVA))
        refuse("the catch block at " + hex(Handler.HandlerVA) +
               " is in no function of the unit and has no symbol");
      if (Handler.TypeDescriptorVA) {
        if (!coff_loader::readTypeDescriptorName(*Opts.Image,
                                                 Handler.TypeDescriptorVA))
          refuse("the catch at " + hex(Handler.HandlerVA) +
                 " names a type descriptor the image does not hold");
        if (Handler.Adjectives & ~HandlerAdjectives)
          refuse("the catch at " + hex(Handler.HandlerVA) +
                 " has adjectives 0x" + llvm::utohexstr(Handler.Adjectives));
      } else if (Handler.Adjectives &
                 ~(HandlerAdjectives | CatchAllAdjective)) {
        refuse("the catch at " + hex(Handler.HandlerVA) + " has adjectives 0x" +
               llvm::utohexstr(Handler.Adjectives));
      }
    }
  }
  if (Cxx.IPMap.empty())
    return;
  // An unwind action runs while an exception unwinds, and an exception that
  // leaves it ends the program (__FrameUnwindToState): its calls are plain,
  // whatever state the IP map gives its code.
  for (const CxxUnwindAction &Action : Cxx.UnwindMap)
    if (Action.Kind == CxxUnwindAction::ActionKind::Direct &&
        Action.ActionVA == Func.Entry)
      return;
  // A catch block is a funclet the runtime calls with its parent's
  // establisher frame: its calls pass that frame, and unwind the states of
  // the catch block, down to the state it runs in, whose invoke unwinds the
  // rest.
  for (const CxxTryBlock &Try : Cxx.TryBlocks)
    for (const CxxCatchHandler &Handler : Try.Handlers)
      if (Handler.HandlerVA == Func.Entry) {
        MsvcCatchFunclet = true;
        MsvcFloor = Try.TryHigh + 1;
      }
  // An FH4 catch funclet with a FuncInfo of its own, whose tries do not
  // list it, numbers its own states; the invoke that runs it unwinds its
  // parent's.
  if (Cxx.IsCatchFunclet && !MsvcCatchFunclet) {
    MsvcCatchFunclet = true;
    MsvcFloor = -1;
  }
  if (MsvcCatchFunclet) {
    const auto &Registers =
        getTargetRegInfo(Opts.TheArch).integerParamRegs(Opts.Format);
    for (size_t I = 0; I < Func.Params.size(); ++I)
      if (Registers.size() > 1 && Func.Params[I].RegOff == Registers[1])
        MsvcFrameParam = static_cast<int>(I);
  } else {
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

  // The state at a call is the state the IP map gives its return address:
  // the runtime reads the state from the address a frame resumes at.
  Decoder Decode;
  if (!Decode.init(*Opts.Image))
    refuse("its instructions cannot be decoded");
  Decode.setDetail(false);
  auto ReturnAddressOf = [&](va_t Call) -> va_t {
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
    return Call + static_cast<va_t>(Size);
  };
  auto StateAt = [&](va_t Address) {
    int32_t State = -1;
    for (const CxxIPState &Entry : Cxx.IPMap) {
      if (Entry.IP > Address)
        break;
      State = Entry.State;
    }
    return State;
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
      // A try around a catch block is its parent's (neverd_eh_msvc.c).
      if (State < Try.TryLow || State > Try.TryHigh || Try.TryLow < MsvcFloor)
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
          // Only a return the catch block reaches: none follows a call
          // that does not return, as a rethrow.
          const HighFlowGraph Flow(Funclet->second->Body, isNoReturnCallStmt);
          std::set<const HighStmt *> Reached;
          if (Flow.Complete) {
            std::vector<size_t> Work = {Flow.Entry};
            std::vector<bool> Seen(Flow.Nodes.size(), false);
            while (!Work.empty()) {
              const size_t Node = Work.back();
              Work.pop_back();
              if (Node >= Seen.size() || Seen[Node])
                continue;
              Seen[Node] = true;
              if (Flow.Nodes[Node].Statement)
                Reached.insert(Flow.Nodes[Node].Statement);
              for (size_t Next : Flow.Nodes[Node].Successors)
                Work.push_back(Next);
            }
          }
          walkStmts(Funclet->second->Body, [&](const HighStmt &S) {
            if (S.Kind != StmtKind::Return || !S.RetVal ||
                (Flow.Complete && !Reached.count(&S)))
              return;
            const HighExpr *Value = unwrapIntegerView(S.RetVal.get());
            if (!Value || Value->Kind != ExprKind::Const)
              refuse("the catch block at " + hex(Handler.HandlerVA) +
                     " returns a continuation its code computes");
            Note(Value->ConstVal);
          });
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

  // Every call in a state is the value of its own statement, which
  // writeItaniumInvoke prints.
  std::function<void(const HighExpr &, const HighExpr *)> CheckNested =
      [&](const HighExpr &E, const HighExpr *Statement) {
        if (&E != Statement && E.Kind == ExprKind::Call &&
            E.IntrinsicId == Intrinsic::None && !E.IsTailCall) {
          if (!E.CallSiteAddr)
            refuse("a call no instruction makes cannot be told in a state");
          if (StateAt(ReturnAddressOf(E.CallSiteAddr)) >= 0)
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
    if (Call && (Call->IntrinsicId != Intrinsic::None || Call->IsTailCall))
      Call = nullptr;
    forEachExpr(S, [&](const ExprPtr &E) {
      if (E)
        CheckNested(*E, Call);
    });
    if (!Call)
      return;
    if (!Call->CallSiteAddr)
      refuse("a call no instruction makes cannot be told in a state");
    const int32_t State = StateAt(ReturnAddressOf(Call->CallSiteAddr));
    if (State < 0)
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
  if (Record && !MsvcInvokes.empty())
    MsvcFunctionTable = functionIdentifier(Func) + "_eh";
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
       << Action.ObjectOffset << "}";
  }
  OS << "};\n";
  for (size_t I = 0; I < Cxx.TryBlocks.size(); ++I) {
    const CxxTryBlock &Try = Cxx.TryBlocks[I];
    if (Try.Handlers.empty())
      refuse("a try block has no catch");
    OS << "static const neverd_eh_msvc_handler " << Table << "_try_" << I
       << "[] = {";
    for (size_t J = 0; J < Try.Handlers.size(); ++J) {
      const CxxCatchHandler &Handler = Try.Handlers[J];
      std::string Type = "0";
      if (Handler.TypeDescriptorVA) {
        const std::optional<llvm::StringRef> Name =
            coff_loader::readTypeDescriptorName(*Opts.Image,
                                                Handler.TypeDescriptorVA);
        if (!Name)
          refuse("the catch at " + hex(Handler.HandlerVA) +
                 " names a type descriptor the image does not hold");
        Type = cString(*Name);
        if (Handler.Adjectives & ~HandlerAdjectives)
          refuse("the catch at " + hex(Handler.HandlerVA) +
                 " has adjectives 0x" + llvm::utohexstr(Handler.Adjectives));
      } else if (Handler.Adjectives &
                 ~(HandlerAdjectives | CatchAllAdjective)) {
        refuse("the catch at " + hex(Handler.HandlerVA) + " has adjectives 0x" +
               llvm::utohexstr(Handler.Adjectives));
      }
      OS << (J ? ", " : "") << "{0x"
         << llvm::utohexstr(Handler.Adjectives & HandlerAdjectives) << ", "
         << Type << ", " << Handler.CatchObjectOffset
         << ", (uintptr_t (*)(uintptr_t, uintptr_t))"
         << FunctionNamed(Handler.HandlerVA, "catch block") << "}";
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
  OS << "static const neverd_eh_msvc_function " << Table << " = {" << Table
     << "_unwind, " << Cxx.UnwindMap.size() << ", "
     << (Cxx.TryBlocks.empty() ? std::string("0") : Table + "_tries") << ", "
     << Cxx.TryBlocks.size() << "};\n";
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
  OS << "if (neverd_eh_msvc_invoke(" << Thunk << ", &neverd_eh_call, &"
     << MsvcFunctionTable << ", " << Invoke.State << ", " << MsvcFloor << ", "
     << MsvcEstablisherFrame << ", &neverd_eh_continuation)) {\n";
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
}

} // namespace neverd
